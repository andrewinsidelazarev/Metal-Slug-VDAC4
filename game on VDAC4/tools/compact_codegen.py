"""Adapt 68000 discovery to R-Type's one-copy-per-ROM-page translation layout.

The upstream decoder/emitter retain 68000 operand, flag and cycle semantics.
Only instruction ownership changes: overlapping discovered routines are merged
into 4 KiB pages, as in R-Type VDAC4's vdac4_logic_codegen.py. Each discovered
instruction is emitted once. Cross-page edges become dispatcher entries.
Unknown indirect
targets still require profiling; this transformation does not invent coverage.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "third_party/metalslug/neogeorecomp/tools/m68krecomp/recomp.c"

ADAPTER = r'''
/* Metal Slug VDAC4: ROM-page partition, following R-Type's codegen layout.
 * No opcode/flag/cycle semantics are changed. */
static void compact_rom_pages(void) {
    for (int i = 0; i < s_nrt; ++i) {
        for (int k = 0; k < s_rt[i].n; ++k) {
            uint32_t a = s_rt[i].addrs[k];
            *owner_slot(a) = 0; /* mark discovered, including ordinary fallthrough */
            const insn_t *in = decode_at(a);
            uint32_t next = a + (uint32_t)in->len;
            if ((a >> 12) != (next >> 12)) mark_label(next);
            if ((in->op == OP_BRA || in->op == OP_BCC || in->op == OP_DBCC)
                    && (a >> 12) != (in->target >> 12)) mark_label(in->target);
        }
        free(s_rt[i].addrs);
    }
    free(s_rt); s_rt = NULL; s_nrt = s_caprt = 0;
    for (int ri = 0; ri < s_nreg; ++ri) {
        region_t *r = &s_reg[ri];
        for (uint32_t page = 0; page < r->size; page += 0x1000) {
            uint32_t end = page + 0x1000;
            if (end > r->size) end = r->size;
            uint32_t *addrs = (uint32_t *)malloc(0x800 * sizeof(uint32_t));
            int count = 0;
            for (uint32_t off = page; off < end; off += 2) {
                if (r->owner[off / 2] < 0) continue;
                addrs[count++] = r->base + off;
                r->owner[off / 2] = (r->flags[off / 2] & (F_SEED | F_LABEL)) ? s_nrt : -1;
            }
            if (!count) { free(addrs); continue; }
            if (s_nrt == s_caprt) {
                s_caprt = s_caprt ? s_caprt * 2 : 128;
                s_rt = (routine_t *)realloc(s_rt, (size_t)s_caprt * sizeof(routine_t));
            }
            s_rt[s_nrt].seed = r->base + page;
            s_rt[s_nrt].addrs = addrs;
            s_rt[s_nrt].n = count;
            ++s_nrt;
        }
    }
}

/* Metal Slug VDAC4: промежуточное представление для переводчика на Python
 * (tools/lift68k.py). Строка P — страница; строка I — инструкция со всеми
 * полями разбора; e=1 — адрес входит в таблицу диспетчера. */
static void dump_ea(FILE *o, const ea_t *e) {
    fprintf(o, " %d %d %d %d %d %u", (int)e->mode, e->reg, (int)e->disp, e->xreg, e->xlong, (unsigned)e->value);
}
static void dump_ir(const char *dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/recomp_ir.txt", dir);
    FILE *o = fopen(path, "w");
    if (!o) { fprintf(stderr, "error: cannot write %s\n", path); return; }
    for (int i = 0; i < s_nrt; ++i) {
        fprintf(o, "P %u %d\n", (unsigned)s_rt[i].seed, s_rt[i].n);
        for (int k = 0; k < s_rt[i].n; ++k) {
            uint32_t a = s_rt[i].addrs[k];
            const insn_t *in = decode_at(a);
            int32_t *ow = owner_slot(a);
            fprintf(o, "I %u %d %u %s %d", (unsigned)a, in->len, (unsigned)in->opcode, op_name(in->op), in->size);
            dump_ea(o, &in->src); dump_ea(o, &in->dst);
            fprintf(o, " %d %u %u %d %d %d %d\n", in->cond, (unsigned)in->target, (unsigned)in->reglist,
                    in->shift_reg, in->data, rc_base_cycles(in->opcode), ow && *ow == i);
        }
    }
    fclose(o);
}
'''


def main() -> None:
    source = SOURCE.read_text(encoding="utf-8")
    anchor = "static int generate(const char *out, int nfiles, const char *name, int scan_pointers) {"
    discovery = "    while (s_nwork) explore(s_work[--s_nwork]);"
    for needle in (anchor, discovery):
        if source.count(needle) != 1:
            raise RuntimeError("Upstream generator changed; review the page adapter")
    source = source.replace(anchor, ADAPTER + "\n" + anchor)
    # Partition after upstream ownership assignment: otherwise its later seed
    # pass could add a page base that was never decoded as an instruction.
    ownership_done = "    size_t insns = 0;"
    if source.count(ownership_done) != 1:
        raise RuntimeError("Upstream ownership pass changed; review the adapter")
    source = source.replace(ownership_done, "    compact_rom_pages();\n    dump_ir(out);\n" + ownership_done)
    output = ROOT / "build/compact_recomp.c"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(source, encoding="utf-8")


if __name__ == "__main__":
    main()
