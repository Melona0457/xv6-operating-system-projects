#ifndef VM_PUB_H
#define VM_PUB_H

//#include "mmu.h"   // pte_t, pde_t, PGSIZE 등

pte_t* walkpgdir_pub(pde_t *pgdir, const void *va);
void pte_update_flags(pde_t *pgdir, uint va, uint set_mask, uint clear_mask);
int  pgprot_set(uint va, uint set_mask, uint clear_mask); // (옵션) sys용
int vm_dupmap(pde_t *pgdir, void *src, void *dst, int keep_writable);

#endif

