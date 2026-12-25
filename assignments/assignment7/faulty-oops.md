# Kernel oops from /dev/faulty

I ran this command as root in the QEMU image (kernel 6.1.44, aarch64):

    echo "hello_world" > /dev/faulty

The kernel printed the oops below and killed the shell that did the write.

## Oops output

    Unable to handle kernel NULL pointer dereference at virtual address 0000000000000000
    Mem abort info:
      ESR = 0x0000000096000045
      EC = 0x25: DABT (current EL), IL = 32 bits
      SET = 0, FnV = 0
      EA = 0, S1PTW = 0
      FSC = 0x05: level 1 translation fault
    Data abort info:
      ISV = 0, ISS = 0x00000045
      CM = 0, WnR = 1
    user pgtable: 4k pages, 39-bit VAs, pgdp=0000000041b53000
    [0000000000000000] pgd=0000000000000000, p4d=0000000000000000, pud=0000000000000000
    Internal error: Oops: 0000000096000045 [#1] SMP
    Modules linked in: hello(O) faulty(O) scull(O) [last unloaded: scull(O)]
    CPU: 0 PID: 169 Comm: sh Tainted: G           O       6.1.44 #1
    Hardware name: linux,dummy-virt (DT)
    pstate: 80000005 (Nzcv daif -PAN -UAO -TCO -DIT -SSBS BTYPE=--)
    pc : faulty_write+0x10/0x20 [faulty]
    lr : vfs_write+0xc8/0x390
    sp : ffffffc008df3d20
    x29: ffffffc008df3d80 x28: ffffff8001b86a00 x27: 0000000000000000
    x26: 0000000000000000 x25: 0000000000000000 x24: 0000000000000000
    x23: 000000000000000c x22: 000000000000000c x21: ffffffc008df3dc0
    x20: 00000055699a0c70 x19: ffffff8001dcd600 x18: 0000000000000000
    x17: 0000000000000000 x16: 0000000000000000 x15: 0000000000000000
    x14: 0000000000000000 x13: 0000000000000000 x12: 0000000000000000
    x11: 0000000000000000 x10: 0000000000000000 x9 : 0000000000000000
    x8 : 0000000000000000 x7 : 0000000000000000 x6 : 0000000000000000
    x5 : 0000000000000001 x4 : ffffffc000787000 x3 : ffffffc008df3dc0
    x2 : 000000000000000c x1 : 0000000000000000 x0 : 0000000000000000
    Call trace:
     faulty_write+0x10/0x20 [faulty]
     ksys_write+0x74/0x110
     __arm64_sys_write+0x1c/0x30
     invoke_syscall+0x54/0x130
     el0_svc_common.constprop.0+0x44/0xf0
     do_el0_svc+0x2c/0xc0
     el0_svc+0x2c/0x90
     el0t_64_sync_handler+0xf4/0x120
     el0t_64_sync+0x18c/0x190
    Code: d2800001 d2800000 d503233f d50323bf (b900003f) 
    ---[ end trace 0000000000000000 ]---

## What the output says

- **Unable to handle kernel NULL pointer dereference at virtual address 0**: kernel code used address 0, which is not mapped to any memory.
- **EC = 0x25: DABT (current EL)**: the fault was a data access made by the kernel itself, not by a user program.
- **WnR = 1**: the access was a write, not a read.
- **Comm: sh, PID 169**: the process that called into the driver was the shell running `echo`.
- **Tainted: G O**: out-of-tree modules (hello, faulty, scull) are loaded.
- **pc : faulty_write+0x10/0x20 [faulty]**: the crash was 0x10 bytes into the function `faulty_write`, which is 0x20 bytes long and belongs to the `faulty` module.
- **x1 : 0**: the register holding the target address was 0.
- **x2 : 0xc**: the third argument (`count`) was 12, the length of "hello_world" plus the newline.
- **Call trace**: read from bottom to top, the `write` system call went through `ksys_write` into `faulty_write`.
- **Code: ... (b900003f)**: the instruction in brackets is the one that failed.

## Finding the faulty line

I disassembled the module with the Buildroot objdump:

    aarch64-buildroot-linux-gnu-objdump -d faulty.ko

    0000000000000000 <faulty_write>:
       0:	d2800001 	mov	x1, #0x0                   	// #0
       4:	d2800000 	mov	x0, #0x0                   	// #0
       8:	d503233f 	paciasp
       c:	d50323bf 	autiasp
      10:	b900003f 	str	wzr, [x1]
      14:	d65f03c0 	ret
      18:	d503201f 	nop
      1c:	d503201f 	nop

The oops gives offset 0x10. At that offset the instruction is `b900003f`, or `str wzr, [x1]`, which matches the value in brackets on the `Code:` line. It stores zero at the address in `x1`, and the first instruction of the function set `x1` to 0.

In `misc-modules/faulty.c` this is line 53, in `faulty_write`:

    *(int *)0 = 0;

So the driver writes to a NULL pointer. The same method works for a real bug: take the function and offset from the `pc` line, find that offset in the disassembly, and match the instruction to the C source.
