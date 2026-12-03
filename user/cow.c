#include <stdio.h>
#include <error.h>
#include <string.h>
#include <ulib.h>

static volatile int parent_value __attribute__((aligned(4096))) = 11;
static volatile int child_value __attribute__((aligned(4096))) = 22;
static int status __attribute__((aligned(4096))) = -1;
static const int readonly_status = -1;
static unsigned char status_pages[8192] __attribute__((aligned(4096)));

int main(void)
{
    int pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        assert(parent_value == 11);
        child_value = 44;
        assert(child_value == 44);
        exit(7);
    }

    parent_value = 33;
    assert(waitpid(pid, &status) == 0 && status == 7);
    assert(parent_value == 33 && child_value == 22);

    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
        exit(9);

    // The child never writes these pages. Once it exits, only the parent
    // owns them, even though the parent's mappings are still marked COW.
    assert(waitpid(pid, &status) == 0 && status == 9);
    parent_value = 55;
    assert(parent_value == 55 && child_value == 22);

    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        int grandchild = fork();
        assert(grandchild >= 0);
        if (grandchild == 0)
        {
            assert(parent_value == 55);
            parent_value = 77;
            exit(17);
        }
        assert(waitpid(grandchild, &status) == 0 && status == 17);
        assert(parent_value == 55);
        exit(18);
    }
    assert(waitpid(pid, &status) == 0 && status == 18);
    assert(parent_value == 55);

    int peer = fork();
    assert(peer >= 0);
    if (peer == 0)
    {
        for (;;)
            yield();
    }

    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
        exit(0x12345678);

    // Keep a third address space alive so the parent's two pages stay shared.
    assert(waitpid(pid, (int *)&readonly_status) == -E_INVAL);
    unsigned char *cross_page = status_pages + 4096 - 2;
    assert(waitpid(pid, (int *)cross_page) == 0);
    memcpy(&status, cross_page, sizeof(status));
    assert(status == 0x12345678 && parent_value == 55);
    assert(kill(peer) == 0);
    assert(waitpid(peer, NULL) == 0);

    cprintf("cow pass.\n");
    return 0;
}
