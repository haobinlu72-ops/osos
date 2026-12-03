#include <elf.h>
#include <error.h>
#include <stdio.h>
#include <string.h>
#include <ulib.h>

__asm__(".pushsection .rodata.exec_image, \"a\"\n"
        "exec_image:\n"
        ".incbin \"obj/__user_hello.out\"\n"
        "exec_image_end:\n"
        ".popsection\n");
extern const unsigned char exec_image[], exec_image_end[];

static void exec_shared_page(const char *name, size_t name_len, size_t image_size)
{
    struct elfhdr header;
    memcpy(&header, exec_image, sizeof(header));
    size_t table_size = header.e_phnum * sizeof(struct proghdr);
    unsigned char image[image_size + table_size + sizeof(struct proghdr)];
    memcpy(image, exec_image, image_size);
    memcpy(image + image_size, image + header.e_phoff, table_size);

    uintptr_t tail = 0;
    for (size_t offset = 0; offset < table_size; offset += sizeof(struct proghdr))
    {
        struct proghdr segment;
        memcpy(&segment, image + image_size + offset, sizeof(segment));
        if (segment.p_type == ELF_PT_LOAD && segment.p_memsz != 0)
            tail = segment.p_va + segment.p_memsz;
    }
    assert(tail != 0 && tail % 4096 != 0);
    struct proghdr adjacent = {
        .p_type = ELF_PT_LOAD,
        .p_flags = ELF_PF_R | ELF_PF_W,
        .p_va = tail,
        .p_filesz = 1,
        .p_memsz = 1,
        .p_align = 1,
    };
    memcpy(image + image_size + table_size, &adjacent, sizeof(adjacent));
    header.e_phoff = image_size;
    header.e_phnum++;
    memcpy(image, &header, sizeof(header));
    exec(name, name_len, image, sizeof(image));
    panic("same-page ELF exec returned");
}

int main(void)
{
    static const char name[] = "hello";
    static const struct elfhdr invalid = {0};
    size_t image_size = (uintptr_t)exec_image_end - (uintptr_t)exec_image;
    int pid_before = getpid();
    assert(exec(name, sizeof(name) - 1, NULL, image_size) == -E_INVAL);
    assert(exec(NULL, 1, exec_image, image_size) == -E_INVAL);
    assert(getpid() == pid_before);
    cprintf("exec invalid pointers pass.\n");

    int child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        exec(name, sizeof(name) - 1, &invalid, sizeof(invalid));
        panic("invalid ELF exec returned");
    }
    int status = 0;
    assert(waitpid(child, &status) == 0 && status == -E_INVAL_ELF);
    cprintf("exec invalid ELF pass.\n");

    child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        unsigned char image[image_size];
        struct elfhdr hdr;
        memcpy(image, exec_image, image_size);
        memcpy(&hdr, image, sizeof(hdr));
        hdr.e_machine = 0;
        memcpy(image, &hdr, sizeof(hdr));
        exec(name, sizeof(name) - 1, image, image_size);
        panic("ELF for unsupported machine returned");
    }
    assert(waitpid(child, &status) == 0 && status == -E_INVAL_ELF);
    cprintf("exec unsupported machine pass.\n");

    child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        exec(name, sizeof(name) - 1, exec_image, image_size);
        panic("valid ELF exec returned");
    }
    cprintf("exec expecting hello from pid %d.\n", child);
    assert(waitpid(child, &status) == 0 && status == 0);

    child = fork();
    assert(child >= 0);
    if (child == 0)
        exec_shared_page(name, sizeof(name) - 1, image_size);
    assert(waitpid(child, &status) == 0 && status == 0);
    cprintf("exec shared page pass.\n");
    cprintf("exectest pass.\n");
    return 0;
}
