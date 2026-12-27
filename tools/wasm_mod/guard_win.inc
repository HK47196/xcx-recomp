// Stops a wasm mod without the C runtime's longjmp (which ends the process when Control Flow Guard is forced on, see
// runtime/kernel.c exit_now) and without raising an exception (the game's crash handlers never see one).
// guard_call saves what the caller owns, notes the stack pointer and calls fn; guard_trap goes back there and makes
// guard_call return `code`. Windows x64. With a hardware shadow stack it is unwound too (rdssp is a no-op without one).
int guard_call(void (*fn)(void), void *save[2]);
__attribute__((noreturn)) void guard_trap(void *save[2], int code);
__asm__(
    ".text\n.globl guard_call\n.def guard_call; .scl 2; .type 32; .endef\n.seh_proc guard_call\nguard_call:\n"
    "pushq %rbp\n.seh_pushreg %rbp\npushq %rbx\n.seh_pushreg %rbx\npushq %rdi\n.seh_pushreg %rdi\npushq %rsi\n.seh_pushreg %rsi\n"
    "pushq %r12\n.seh_pushreg %r12\npushq %r13\n.seh_pushreg %r13\npushq %r14\n.seh_pushreg %r14\npushq %r15\n.seh_pushreg %r15\n"
    "subq $0xd8, %rsp\n.seh_stackalloc 0xd8\n"
    "movaps %xmm6, 0x20(%rsp)\n.seh_savexmm %xmm6, 0x20\nmovaps %xmm7, 0x30(%rsp)\n.seh_savexmm %xmm7, 0x30\n"
    "movaps %xmm8, 0x40(%rsp)\n.seh_savexmm %xmm8, 0x40\nmovaps %xmm9, 0x50(%rsp)\n.seh_savexmm %xmm9, 0x50\n"
    "movaps %xmm10, 0x60(%rsp)\n.seh_savexmm %xmm10, 0x60\nmovaps %xmm11, 0x70(%rsp)\n.seh_savexmm %xmm11, 0x70\n"
    "movaps %xmm12, 0x80(%rsp)\n.seh_savexmm %xmm12, 0x80\nmovaps %xmm13, 0x90(%rsp)\n.seh_savexmm %xmm13, 0x90\n"
    "movaps %xmm14, 0xa0(%rsp)\n.seh_savexmm %xmm14, 0xa0\nmovaps %xmm15, 0xb0(%rsp)\n.seh_savexmm %xmm15, 0xb0\n"
    ".seh_endprologue\n"
    "movq %rsp, (%rdx)\nxorl %eax, %eax\nrdsspq %rax\nmovq %rax, 8(%rdx)\n"
    "callq *%rcx\nxorl %eax, %eax\n"
    "guard_out:\n"
    "movaps 0x20(%rsp), %xmm6\nmovaps 0x30(%rsp), %xmm7\nmovaps 0x40(%rsp), %xmm8\nmovaps 0x50(%rsp), %xmm9\n"
    "movaps 0x60(%rsp), %xmm10\nmovaps 0x70(%rsp), %xmm11\nmovaps 0x80(%rsp), %xmm12\nmovaps 0x90(%rsp), %xmm13\n"
    "movaps 0xa0(%rsp), %xmm14\nmovaps 0xb0(%rsp), %xmm15\n"
    "addq $0xd8, %rsp\npopq %r15\npopq %r14\npopq %r13\npopq %r12\npopq %rsi\npopq %rdi\npopq %rbx\npopq %rbp\nretq\n.seh_endproc\n"
    ".globl guard_trap\nguard_trap:\n"
    "movq (%rcx), %rsp\nmovq 8(%rcx), %r8\nmovl %edx, %eax\ntestq %r8, %r8\nje guard_out\n"
    "xorl %r9d, %r9d\nrdsspq %r9\nsubq %r9, %r8\nshrq $3, %r8\n"   // shadow stack slots to drop, at most 255 a time
    "1: testq %r8, %r8\nje guard_out\nmovl $255, %r9d\ncmpq %r9, %r8\ncmovbq %r8, %r9\nincsspq %r9\nsubq %r9, %r8\njmp 1b\n");
