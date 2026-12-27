// guard.inc for Linux x64 (System V calls): the callee keeps rbx, rbp, r12-r15 and the float control words, no xmm.
// No shadow stack handling: SteamOS does not turn one on for programs, and the library is not marked for it.
__attribute__((visibility("hidden"))) int guard_call(void (*fn)(void), void *save[2]);
__attribute__((noreturn, visibility("hidden"))) void guard_trap(void *save[2], int code);
__asm__(
    ".text\n.globl guard_call\n.hidden guard_call\n.type guard_call,@function\nguard_call:\n.cfi_startproc\n"
    "pushq %rbp\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %rbp, 0\npushq %rbx\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %rbx, 0\n"
    "pushq %r12\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %r12, 0\npushq %r13\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %r13, 0\n"
    "pushq %r14\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %r14, 0\npushq %r15\n.cfi_adjust_cfa_offset 8\n.cfi_rel_offset %r15, 0\n"
    "subq $8, %rsp\n.cfi_adjust_cfa_offset 8\n"
    "stmxcsr (%rsp)\nfnstcw 4(%rsp)\n"
    "movq %rsp, (%rsi)\ncallq *%rdi\nxorl %eax, %eax\n"
    "guard_out:\n"
    "ldmxcsr (%rsp)\nfldcw 4(%rsp)\naddq $8, %rsp\n.cfi_adjust_cfa_offset -8\n"
    "popq %r15\n.cfi_adjust_cfa_offset -8\npopq %r14\n.cfi_adjust_cfa_offset -8\npopq %r13\n.cfi_adjust_cfa_offset -8\n"
    "popq %r12\n.cfi_adjust_cfa_offset -8\npopq %rbx\n.cfi_adjust_cfa_offset -8\npopq %rbp\n.cfi_adjust_cfa_offset -8\nretq\n"
    ".cfi_endproc\n.size guard_call, .-guard_call\n"
    ".globl guard_trap\n.hidden guard_trap\n.type guard_trap,@function\nguard_trap:\n"
    "movq (%rdi), %rsp\nmovl %esi, %eax\njmp guard_out\n.size guard_trap, .-guard_trap\n");
