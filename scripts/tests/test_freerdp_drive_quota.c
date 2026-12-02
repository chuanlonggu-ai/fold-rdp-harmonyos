// Build against the patched drive/client include directory and run with a fresh,
// empty test directory. All fixture files are small; the quota tests use deltas.
#include "drive_quota.h"
#include <assert.h>
#include <stdio.h>

int main(int argc, char** argv)
{
    assert(argc == 2);
    assert(drive_quota_read_allowed(0));
    assert(drive_quota_read_allowed(DRIVE_READ_LIMIT));
    assert(!drive_quota_read_allowed(DRIVE_READ_LIMIT + 1));
    assert(!drive_quota_read_allowed(UINT32_MAX));
    assert(!drive_quota_space_ok(DRIVE_SPACE_RESERVE - 1, 0));
    assert(drive_quota_space_ok(DRIVE_SPACE_RESERVE + 16, 16));
    assert(!drive_quota_space_ok(DRIVE_SPACE_RESERVE + 16, 17));

    int root = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    assert(flock(root, LOCK_EX) == 0);
    int second = open(argv[1], O_RDONLY | O_DIRECTORY);
    assert(second >= 0);
    assert(flock(second, LOCK_EX | LOCK_NB) != 0);
    assert(errno == EWOULDBLOCK);

    assert(drive_quota_allows(root, DRIVE_SHARE_LIMIT, 0, true));
    assert(!drive_quota_allows(root, DRIVE_SHARE_LIMIT + 1, 0, true));
    assert(mkdirat(root, "nested", 0700) == 0);
    int fixture = openat(root, "nested/data", O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(fixture >= 0);
    assert(ftruncate(fixture, 4096) == 0);
    close(fixture);
    assert(drive_quota_allows(root, DRIVE_SHARE_LIMIT - 4096, 1, false));
    assert(!drive_quota_allows(root, DRIVE_SHARE_LIMIT - 4095, 1, false));
    assert(drive_quota_allows(root, 0, 1, false));
    assert(!drive_quota_allows(root, 1, UINT64_MAX, false));
    assert(symlinkat("nested", root, "alias") == 0);
    assert(!drive_quota_allows(root, 1, 1, false));
    close(root);
    assert(flock(second, LOCK_EX | LOCK_NB) == 0);
    close(second);
    puts("read bounds, headroom, cumulative logical sizes, directory locks and link handling passed");
    return 0;
}
