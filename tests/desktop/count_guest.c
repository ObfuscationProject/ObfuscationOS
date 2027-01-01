/* QEMU 8.2 plugin ABI v1, single CPU. The probe is the only service
 * and its static executable includes musl and the two text libraries. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

int qemu_plugin_version = 1;
typedef uint64_t plugin_id;
struct block;
extern void qemu_plugin_register_vcpu_tb_trans_cb(plugin_id, void (*)(plugin_id, struct block*));
extern void qemu_plugin_register_vcpu_tb_exec_inline(struct block*, int, void*, uint64_t);
extern void qemu_plugin_register_vcpu_tb_exec_cb(struct block*, void (*)(unsigned, void*), int, void*);
extern uint64_t qemu_plugin_tb_vaddr(const struct block*);
extern size_t qemu_plugin_tb_n_insns(const struct block*);

static uint64_t instructions, first, begin, end;

static void gate(unsigned cpu, void* start)
{
    (void)cpu;
    if (start)
    {
        first = instructions;
    }
    else
    {
        fprintf(stderr, "count %" PRIu64 "\n", instructions - first);
    }
}

static void translate(plugin_id id, struct block* block)
{
    (void)id;
    uint64_t pc = qemu_plugin_tb_vaddr(block);
    if (pc < 0x40000000 || pc >= 0x41000000)
    {
        return;
    }
    if (pc == begin || pc == end)
    {
        qemu_plugin_register_vcpu_tb_exec_cb(block, gate, 0, pc == begin ? &first : NULL);
    }
    /* Operation zero adds the immediate value to a 64-bit counter. */
    qemu_plugin_register_vcpu_tb_exec_inline(block, 0, &instructions, qemu_plugin_tb_n_insns(block));
}

int qemu_plugin_install(plugin_id id, const void* info, int argc, char** argv)
{
    (void)info;
    if (argc != 2)
    {
        return -1;
    }
    begin = strtoull(argv[0], NULL, 16);
    end = strtoull(argv[1], NULL, 16);
    qemu_plugin_register_vcpu_tb_trans_cb(id, translate);
    return 0;
}
