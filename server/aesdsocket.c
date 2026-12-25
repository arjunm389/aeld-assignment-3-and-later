#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/queue.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define PORT 9000
#define DATA_FILE "/var/tmp/aesdsocketdata"
#define CHUNK 1024
#define TIMESTAMP_SECONDS 10


static volatile sig_atomic_t stop = 0;
static volatile sig_atomic_t server_fd = -1;
static pthread_mutex_t file_lock = PTHREAD_MUTEX_INITIALIZER;
static sem_t timer_quit;

static void on_signal(int sig)
{
    (void)sig;
    int saved_errno = errno;
    stop = 1;
    shutdown(server_fd, SHUT_RDWR);
    errno = saved_errno;
}
static int setup_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1) {
        syslog(LOG_ERR, "sigaction failed: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static int open_server(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        syslog(LOG_ERR, "socket failed: %s", strerror(errno));
        return -1;
    }

    int yes = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) == -1) {
        syslog(LOG_ERR, "setsockopt failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(PORT);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        syslog(LOG_ERR, "bind failed: %s", strerror(errno));
        close(fd);
        return -1;
    }

    return fd;
}

static int append_to_file(const char *buf, size_t len)
{
    int fd = open(DATA_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd == -1) {
        syslog(LOG_ERR, "open failed: %s", strerror(errno));
        return -1;
    }

    while (len > 0) {
        ssize_t n = write(fd, buf, len);
        if (n == -1) {
            syslog(LOG_ERR, "write failed: %s", strerror(errno));
            close(fd);
            return -1;
        }
        buf += n;
        len -= n;
    }

    close(fd);
    return 0;
}

static int send_file(int client)
{
    int fd = open(DATA_FILE, O_RDONLY);
    if (fd == -1) {
        syslog(LOG_ERR, "open failed: %s", strerror(errno));
        return -1;
    }

    char buf[CHUNK];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        ssize_t sent = 0;
        while (sent < n) {
            ssize_t s = send(client, buf + sent, n - sent, MSG_NOSIGNAL);
            if (s == -1 && errno == EINTR) {
                continue;
            }
            if (s == -1) {
                syslog(LOG_ERR, "send failed: %s", strerror(errno));
                close(fd);
                return -1;
            }
            sent += s;
        }
    }

    close(fd);
    return 0;
}

static void handle_client(int client)
{
    char *packet = NULL;
    size_t used = 0;
    size_t size = 0;

    while (!stop) {
        if (used == size) {
            char *bigger = realloc(packet, size + CHUNK);
            if (bigger == NULL) {
                syslog(LOG_ERR, "realloc failed, packet dropped");
                break;
            }
            packet = bigger;
            size += CHUNK;
        }

        ssize_t n = recv(client, packet + used, size - used, 0);
        if (n <= 0) {
            break;
        }
        used += n;

        char *newline;
        while ((newline = memchr(packet, '\n', used)) != NULL) {
            size_t len = newline - packet + 1;
            pthread_mutex_lock(&file_lock);
            bool ok = append_to_file(packet, len) == 0 && send_file(client) == 0;
            pthread_mutex_unlock(&file_lock);

            if (!ok) {
                free(packet);
                return;
            }

            memmove(packet, packet + len, used - len);
            used -= len;
        }
    }

    free(packet);
}

struct client_thread {
    pthread_t thread;
    int fd;
    char ip[INET_ADDRSTRLEN];
    atomic_bool done;
    SLIST_ENTRY(client_thread) next;
};

static SLIST_HEAD(client_list, client_thread) clients =
    SLIST_HEAD_INITIALIZER(clients);

static void *client_main(void *arg)
{
    struct client_thread *me = arg;

    handle_client(me->fd);

    shutdown(me->fd, SHUT_RDWR);
    syslog(LOG_INFO, "Closed connection from %s", me->ip);
    me->done = true;
    return NULL;
}

static void start_client(int fd, const char *ip)
{
    struct client_thread *node = calloc(1, sizeof(*node));
    if (node == NULL) {
        syslog(LOG_ERR, "calloc failed, connection dropped");
        close(fd);
        return;
    }
    node->fd = fd;
    strcpy(node->ip, ip);

    int rc = pthread_create(&node->thread, NULL, client_main, node);
    if (rc != 0) {
        syslog(LOG_ERR, "pthread_create failed: %s", strerror(rc));
        close(fd);
        free(node);
        return;
    }
    SLIST_INSERT_HEAD(&clients, node, next);
}

static void join_clients(bool all)
{
    struct client_thread *node = SLIST_FIRST(&clients);

    while (node != NULL) {
        struct client_thread *next = SLIST_NEXT(node, next);
        if (all || node->done) {
            shutdown(node->fd, SHUT_RDWR);
            pthread_join(node->thread, NULL);
            close(node->fd);
            SLIST_REMOVE(&clients, node, client_thread, next);
            free(node);
        }
        node = next;
    }
}
static void write_timestamp(void)
{
    char line[64];
    struct tm tm;
    time_t now = time(NULL);

    localtime_r(&now, &tm);
    size_t len = strftime(line, sizeof(line),
                          "timestamp:%a, %d %b %Y %T %z\n", &tm);

    pthread_mutex_lock(&file_lock);
    append_to_file(line, len);
    pthread_mutex_unlock(&file_lock);
}

static void *timer_main(void *arg)
{
    (void)arg;
    struct timespec deadline;
    int rc;

    do {
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += TIMESTAMP_SECONDS;

        while ((rc = sem_timedwait(&timer_quit, &deadline)) == -1 &&
               errno == EINTR) {
        }
        if (rc == -1) {
            write_timestamp();
        }
    } while (rc == -1);

    return NULL;
}

static int become_daemon(void)
{
    pid_t pid = fork();
    if (pid == -1) {
        syslog(LOG_ERR, "fork failed: %s", strerror(errno));
        return -1;
    }
    if (pid > 0) {
        exit(0);
    }

    if (setsid() == -1 || chdir("/") == -1) {
        syslog(LOG_ERR, "daemon setup failed: %s", strerror(errno));
        return -1;
    }

    int fd = open("/dev/null", O_RDWR);
    if (fd == -1) {
        syslog(LOG_ERR, "open failed: %s", strerror(errno));
        return -1;
    }
    dup2(fd, STDIN_FILENO);
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) {
        close(fd);
    }
    return 0;
}

int main(int argc, char *argv[])
{
    bool daemon_mode = (argc > 1 && strcmp(argv[1], "-d") == 0);

    openlog("aesdsocket", LOG_PID, LOG_USER);

    if (setup_signals() == -1) {
        return -1;
    }

    int server = open_server();
    if (server == -1) {
        return -1;
    }
    server_fd = server;

    if (listen(server, 10) == -1) {
        syslog(LOG_ERR, "listen failed: %s", strerror(errno));
        close(server);
        return -1;
    }

    if (daemon_mode && become_daemon() == -1) {
        close(server);
        return -1;
    }
    pthread_t timer;
    sem_init(&timer_quit, 0, 0);
    int rc = pthread_create(&timer, NULL, timer_main, NULL);
    if (rc != 0) {
        syslog(LOG_ERR, "pthread_create failed: %s", strerror(rc));
        close(server);
        return -1;
    }

    while (!stop) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int client = accept(server, (struct sockaddr *)&peer, &len);
        if (client == -1 && (stop || errno == EINTR)) {
            continue;
        }
        if (client == -1) {
            syslog(LOG_ERR, "accept failed: %s", strerror(errno));
            break;
        }

        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        syslog(LOG_INFO, "Accepted connection from %s", ip);

        start_client(client, ip);
        join_clients(false);
    }

    if (stop) {
        syslog(LOG_INFO, "Caught signal, exiting");
    }

    join_clients(true);
    sem_post(&timer_quit);
    pthread_join(timer, NULL);
    sem_destroy(&timer_quit);    
    close(server);
    unlink(DATA_FILE);
    closelog();
    return 0;
}
