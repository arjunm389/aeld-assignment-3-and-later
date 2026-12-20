#!/bin/sh
# Line 1 says "run this file with bash"

# 1. Check the arguments
if [ $# -lt 2 ]; then
    echo "Error: two arguments required: <filesdir> <searchstr>"
    exit 1
fi

# 2. Give the arguments readable names
filesdir=$1
searchstr=$2

# 3. Check that filesdir is a real directory
if [ ! -d "$filesdir" ]; then
    echo "Error: $filesdir is not a directory"
    exit 1
fi

# 4. Count
X=$(find "$filesdir" -type f | wc -l)
Y=$(grep -r "$searchstr" "$filesdir" | wc -l)

# 5. Report
echo "The number of files are $X and the number of matching lines are $Y"