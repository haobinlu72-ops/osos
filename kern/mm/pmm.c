#include <default_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
#include <sbi.h>
#include <dtb.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;

static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);
static void check_cow_oom(void);

// init_pmm_manager - initialize a pmm_manager instance
static void init_pmm_manager(void)
{
    pmm_manager = &default_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
static void init_memmap(struct Page *base, size_t n)
{
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
struct Page *alloc_pages(size_t n)
{
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
void free_pages(struct Page *base, size_t n)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
size_t nr_free_pages(void)
{
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 请补充你在lab2中的代码
static void page_init(void) {
    uint64_t base = get_memory_base();
    uint64_t size = get_memory_size();
    if (base != DRAM_BASE || size == 0 || size > ~(uint64_t)0 - base) {
        panic("invalid DTB memory range");
    }

    va_pa_offset = PHYSICAL_MEMORY_OFFSET;
    uint64_t memory_end = base + size;
    uintptr_t end_pa = memory_end < (KERNTOP - va_pa_offset)
                           ? memory_end : (KERNTOP - va_pa_offset);
    end_pa = ROUNDDOWN(end_pa, PGSIZE);
    if (end_pa <= (KERNBASE - va_pa_offset)) {
        panic("RAM does not cover the kernel");
    }
    npage = PPN(end_pa);

    extern char end[];
    uintptr_t kernel_end_pa = PADDR(end);
    if (kernel_end_pa < (KERNBASE - va_pa_offset) || kernel_end_pa > end_pa) {
        panic("kernel is outside managed RAM");
    }

    size_t descriptor_count = npage - nbase;
    uintptr_t descriptor_pa = ROUNDUP(kernel_end_pa, PGSIZE);
    if (descriptor_pa > end_pa ||
        descriptor_count > (end_pa - descriptor_pa) / sizeof(struct Page)) {
        panic("insufficient RAM for page descriptors");
    }

    pages = (struct Page *)(descriptor_pa + va_pa_offset);
    for (size_t i = 0; i < descriptor_count; ++i) {
        pages[i].flags = 0;
        pages[i].property = 0;
        set_page_ref(&pages[i], 0);
        SetPageReserved(&pages[i]);
        list_init(&pages[i].page_link);
    }

    uintptr_t free_begin = ROUNDUP(
        descriptor_pa + descriptor_count * sizeof(struct Page), PGSIZE);
    cprintf("physical memory: [0x%016lx, 0x%016lx)\n", base, memory_end);
    if (free_begin < end_pa) {
        init_memmap(pa2page(free_begin), (end_pa - free_begin) / PGSIZE);
    }
}


// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
void pmm_init(void)
{
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pte_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);

    check_pgdir();

    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);

    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();
    check_cow_oom();

    kmalloc_init();
}

// A read-only walk may stop at a 1 GiB or 2 MiB leaf. A walk that
// creates a 4 KiB mapping must never overwrite or descend through a large leaf.
static pte_t *walk_pte(pde_t *pgdir, uintptr_t la, bool create, size_t *span)
{
    const unsigned int shifts[] = {PDX1SHIFT, PDX0SHIFT};
    for (size_t i = 0; i < sizeof(shifts) / sizeof(shifts[0]); i++)
    {
        pde_t *entry = &pgdir[(la >> shifts[i]) & (NPDEENTRY - 1)];
        if (!(*entry & PTE_V))
        {
            struct Page *page;
            if (!create || (page = alloc_page()) == NULL)
                return NULL;
            set_page_ref(page, 1);
            memset(page2kva(page), 0, PGSIZE);
            *entry = ptd_create(page2ppn(page));
        }
        else if (*entry & (PTE_R | PTE_W | PTE_X))
        {
            size_t size = (size_t)1 << shifts[i];
            if (create || ((*entry & PTE_W) && !(*entry & PTE_R)) ||
                (PTE_ADDR(*entry) & (size - 1)) != 0)
                return NULL;
            *span = size;
            return entry;
        }
        pgdir = KADDR(PDE_ADDR(*entry));
    }
    *span = PGSIZE;
    return &pgdir[PTX(la)];
}

pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
{
    size_t span;
    return walk_pte(pgdir, la, create, &span);
}

struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    size_t span;
    pte_t *ptep = walk_pte(pgdir, la, 0, &span);
    if (ptep_store != NULL)
        *ptep_store = ptep;
    if (ptep != NULL && (*ptep & PTE_V))
        return pa2page(PTE_ADDR(*ptep) + (la & (span - 1)));
    return NULL;
}

// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    {
        struct Page *page = pte2page(*ptep);
        page_ref_dec(page);
        if (page_ref(page) == 0)
        {
            free_page(page);
        }
        *ptep = 0;
        tlb_invalidate(pgdir, la);
    }
}

void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        size_t span;
        pte_t *ptep = walk_pte(pgdir, start, 0, &span);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (span != PGSIZE)
        {
            start = ROUNDDOWN(start, span) + span;
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));


    for (uintptr_t base = ROUNDDOWN(start, PDSIZE); base < end; base += PDSIZE)
    {
        pde_t *root = &pgdir[PDX1(base)];
        if (!(*root & PTE_V) || (*root & (PTE_R | PTE_W | PTE_X)))
            continue;
        pde_t *dir = page2kva(pde2page(*root));
        for (size_t i = 0; i < NPTEENTRY; i++)
        {
            if (!(dir[i] & PTE_V) || (dir[i] & (PTE_R | PTE_W | PTE_X)))
                continue;
            pte_t *table = page2kva(pde2page(dir[i]));
            size_t j = 0;
            while (j < NPTEENTRY && !(table[j] & PTE_V))
                j++;
            if (j == NPTEENTRY)
            {
                free_page(pde2page(dir[i]));
                dir[i] = 0;
            }
        }
        size_t i = 0;
        while (i < NPTEENTRY && !(dir[i] & PTE_V))
            i++;
        if (i == NPTEENTRY)
        {
            free_page(pde2page(*root));
            *root = 0;
        }
    }
}

//lab5 function3 2412950
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0 && USER_ACCESS(start, end));
    for (uintptr_t va = start; va < end; va += PGSIZE)
    {
        size_t span;
        pte_t *pte = walk_pte(from, va, 0, &span);
        if (pte == NULL || !(*pte & PTE_V))
            continue;
        if (span != PGSIZE)
            return -E_INVAL;
        uint32_t perm = *pte & (PTE_U | PTE_R | PTE_W | PTE_X | PTE_COW);
        struct Page *page = pte2page(*pte);
        if (!share)
        {
            struct Page *copy = alloc_page();
            if (copy == NULL)
                return -E_NO_MEM;
            memcpy(page2kva(copy), page2kva(page), PGSIZE);
            if (perm & PTE_COW)
                perm = (perm | PTE_W) & ~PTE_COW;
            int ret = page_insert(to, copy, va, perm);
            if (ret != 0)
            {
                free_page(copy);
                return ret;
            }
            continue;
        }
        if (perm & PTE_W)
            perm = (perm & ~PTE_W) | PTE_COW;
        int ret = page_insert(to, page, va, perm);
        if (ret != 0)
            return ret;
        if (*pte & PTE_W)
        {
            *pte = (*pte & ~PTE_W) | PTE_COW;
            tlb_invalidate(from, va);
        }
    }
    return 0;
}

int resolve_cow(pde_t *pgdir, uintptr_t addr)
{
    uintptr_t va = ROUNDDOWN(addr, PGSIZE);
    size_t span;
    pte_t *pte = walk_pte(pgdir, va, 0, &span);
    if (pte == NULL || span != PGSIZE ||
        (*pte & (PTE_V | PTE_U | PTE_R | PTE_W | PTE_COW)) != (PTE_V | PTE_U | PTE_R | PTE_COW))
        return -E_FAULT;
    struct Page *page = pte2page(*pte);
    if (page_ref(page) == 1)
    {
        *pte = (*pte | PTE_W) & ~PTE_COW;
        tlb_invalidate(pgdir, va);
        return 0;
    }

    struct Page *copy = alloc_page();
    if (copy == NULL)
        return -E_NO_MEM;
    memcpy(page2kva(copy), page2kva(page), PGSIZE);
    uint32_t perm = (*pte & (PTE_U | PTE_R | PTE_X)) | PTE_W;
    int ret = page_insert(pgdir, copy, va, perm);
    if (ret != 0)
        free_page(copy);
    return ret;
}
 


//lab4 请补充你在lab4中的代码
void page_remove(pde_t *pgdir, uintptr_t la)
{
    size_t span;
    pte_t *pte = walk_pte(pgdir, la, 0, &span);
    if (pte != NULL && span == PGSIZE)
        page_remove_pte(pgdir, la, pte);
}

int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    const uint32_t allowed = PTE_V | PTE_R | PTE_W | PTE_X | PTE_U |
                             PTE_G | PTE_A | PTE_D | PTE_COW;
    if ((perm & ~allowed) || !(perm & (PTE_R | PTE_X)) ||
        ((perm & PTE_W) && !(perm & PTE_R)) ||
        ((perm & PTE_COW) &&
         (perm & (PTE_R | PTE_U | PTE_W | PTE_G)) != (PTE_R | PTE_U)))
        return -E_INVAL;

    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL)
    {
        return -E_NO_MEM;
    }
    /* Pin first: replacing the same page must not free it transiently. */
    page_ref_inc(page);
    if (*ptep & PTE_V)
    {
        struct Page *old = pte2page(*ptep);
        if (old == page)
        {
            page_ref_dec(page);
        }
        else
        {
            page_remove(pgdir, la);
        }
    }
    *ptep = pte_create(page2ppn(page), perm);
    tlb_invalidate(pgdir, la);
    return 0;
}



// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    asm volatile("sfence.vma %0" : : "r"(la) : "memory");
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void)
{
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(p1 != NULL);
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == -E_INVAL);
    assert(get_pte(boot_pgdir_va, 0x0, 0) == NULL && page_ref(p1) == 0);
    assert(page_insert(boot_pgdir_va, p1, 0x0, PTE_R) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(p2 != NULL);
    assert(page_insert(boot_pgdir_va, p2, 0, PTE_W) == -E_INVAL);
    assert(page_insert(boot_pgdir_va, p2, 0, PTE_R | PTE_COW) == -E_INVAL);
    assert(page_insert(boot_pgdir_va, p2, 0, PTE_R | PTE_W | PTE_U | PTE_COW) == -E_INVAL);
    assert(get_page(boot_pgdir_va, 0, NULL) == p1 && page_ref(p2) == 0);
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_R | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    assert((boot_pgdir_va[0] & 0x3ff) == PTE_V);
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, PTE_R) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store = nr_free_pages();
    size_t checked = 0;
    for (uintptr_t pa = PADDR(KERNBASE); pa < npage * PGSIZE; pa += PGSIZE)
    {
        uintptr_t va = (uintptr_t)KADDR(pa);
        pte_t *pte;
        assert(get_page(boot_pgdir_va, va, &pte) == pa2page(pa));
        assert((*pte & (PTE_V | PTE_R | PTE_W | PTE_X | PTE_U)) == READ_WRITE_EXEC);
        checked++;
    }
    assert(checked > 0);
    assert(boot_pgdir_va[0] == 0);

    // Exercise an interior 4 KiB frame of a synthetic 2 MiB leaf.
    struct Page *directory = alloc_page();
    assert(directory != NULL);
    pde_t *middle = page2kva(directory);
    memset(middle, 0, PGSIZE);
    middle[0] = pte_create(PPN(DRAM_BASE), READ_WRITE);
    boot_pgdir_va[0] = ptd_create(page2ppn(directory));
    assert(get_page(boot_pgdir_va, PGSIZE, NULL) == pa2page(DRAM_BASE + PGSIZE));
    assert(get_pte(boot_pgdir_va, PGSIZE, 1) == NULL);
    page_remove(boot_pgdir_va, PGSIZE);
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == &middle[0]);
    boot_pgdir_va[0] = 0;
    flush_tlb();
    free_page(directory);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

static void check_cow_oom(void)
{
    size_t baseline = nr_free_pages();
    uintptr_t va = USERBASE;
    uint32_t perm = PTE_R | PTE_U | PTE_COW;
    struct Page *base = alloc_page();
    assert(base != NULL);
    memset(page2kva(base), 0x5a, PGSIZE);
    assert(page_insert(boot_pgdir_va, base, va, perm) == 0);
    assert(page_insert(boot_pgdir_va, base, va + PGSIZE, perm) == 0);
    pte_t *first = get_pte(boot_pgdir_va, va, 0);
    pte_t *second = get_pte(boot_pgdir_va, va + PGSIZE, 0);
    pte_t original = *first;

    list_entry_t held;
    list_init(&held);
    struct Page *page;
    while ((page = alloc_page()) != NULL)
        list_add(&held, &page->page_link);
    assert(nr_free_pages() == 0);
    assert(resolve_cow(boot_pgdir_va, va) == -E_NO_MEM);
    assert(*first == original && *second == original && page_ref(base) == 2);
    assert(((unsigned char *)page2kva(base))[0] == 0x5a);

    while (!list_empty(&held))
    {
        list_entry_t *entry = list_next(&held);
        list_del(entry);
        free_page(le2page(entry, page_link));
    }
    assert(resolve_cow(boot_pgdir_va, va) == 0);
    struct Page *copy = get_page(boot_pgdir_va, va, NULL);
    assert(copy != NULL && copy != base && page_ref(copy) == 1 && page_ref(base) == 1);
    assert((*first & (PTE_W | PTE_COW)) == PTE_W && *second == original);
    assert(memcmp(page2kva(base), page2kva(copy), PGSIZE) == 0);
    unmap_range(boot_pgdir_va, va, va + 2 * PGSIZE);
    exit_range(boot_pgdir_va, va, va + 2 * PGSIZE);
    assert(nr_free_pages() == baseline);
    cprintf("check_cow_oom() succeeded!\n");
}

// perm2str - use string 'u,r,w,-' to present the permission
static const char *perm2str(int perm)
{
    static char str[4];
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = 'r';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = '\0';
    return str;
}

// get_pgtable_items - In [left, right] range of PDT or PT, find a continuous
// linear addr space
//                  - (left_store*X_SIZE~right_store*X_SIZE) for PDT or PT
//                  - X_SIZE=PTSIZE=4M, if PDT; X_SIZE=PGSIZE=4K, if PT
// paramemters:
//  left:        no use ???
//  right:       the high side of table's range
//  start:       the low side of table's range
//  table:       the beginning addr of table
//  left_store:  the pointer of the high side of table's next range
//  right_store: the pointer of the low side of table's next range
//  return value: 0 - not a invalid item range, perm - a valid item range with
//  perm permission
static int get_pgtable_items(size_t left, size_t right, size_t start,
                             uintptr_t *table, size_t *left_store,
                             size_t *right_store)
{
    if (start >= right)
    {
        return 0;
    }
    while (start < right && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start < right)
    {
        if (left_store != NULL)
        {
            *left_store = start;
        }
        int perm = (table[start++] & PTE_USER);
        while (start < right && (table[start] & PTE_USER) == perm)
        {
            start++;
        }
        if (right_store != NULL)
        {
            *right_store = start;
        }
        return perm;
    }
    return 0;
}
