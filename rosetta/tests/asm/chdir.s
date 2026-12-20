/* INT 21h directory normalization against an independently populated A:. */
.code16
.arch i8086
.global _start
_start:
    pushw %ds
    popw %es
    movw $0x0e00, %ax
    xorw %dx, %dx          /* select A: for relative paths */
    int $0x21
    /* Parent of root remains root. */
    movw $root, %dx
    call chdir_ok
    movw $dotdot, %dx
    call chdir_ok
    movw $empty, %di
    call check_cwd
    /* Absolute and relative dot components. */
    movw $nested, %dx
    call chdir_ok
    movw $expect_child, %di
    call check_cwd
    movw $dot, %dx
    call chdir_ok
    movw $expect_child, %di
    call check_cwd
    movw $dotdot, %dx
    call chdir_ok
    movw $expect_parent, %di
    call check_cwd
    movw $dot_child, %dx
    call chdir_ok
    movw $expect_child, %di
    call check_cwd
    movw $double_parent, %dx
    call chdir_ok
    movw $empty, %di
    call check_cwd
    /* Nonexistent/non-directory/too-deep paths must fail, preserving cwd. */
    movw $missing, %dx
    call chdir_bad
    movw $file, %dx
    call chdir_bad
    movw $too_deep, %dx
    call chdir_bad
    movw $too_long, %dx
    call chdir_bad
    movw $empty, %di
    call check_cwd
    movw $0x4c00, %ax
    int $0x21
chdir_ok:
    movb $0x3b, %ah
    int $0x21
    jc fail
    ret
chdir_bad:
    movb $0x3b, %ah
    int $0x21
    jnc fail
    ret
check_cwd:
    movw $cwd, %si
    movw $0x4700, %ax
    movw $1, %dx          /* A: */
    int $0x21
    jc fail
    movw $80, %cx
    cld
compare:
    lodsb
    scasb
    jne fail
    testb %al, %al
    je match
    loop compare
    jmp fail
match:
    ret
fail:
    movw $0x4c01, %ax
    int $0x21
root: .asciz "A:\\"
dotdot: .asciz "A:.."
dot: .asciz "."
nested: .asciz "A:\\PARENT\\CHILD"
dot_child: .asciz ".\\CHILD"
double_parent: .asciz "..\\.."
missing: .asciz "A:\\PARENT\\MISSING"
file: .asciz "A:\\SMALL.DAT"
too_deep: .asciz "A:\\A\\A\\A\\A\\A\\A\\A\\A\\A\\A"
too_long: .asciz "A:\\VERYLONGCOMPONENT"
empty: .asciz ""
expect_parent: .asciz "PARENT"
expect_child: .asciz "PARENT\\CHILD"
cwd: .fill 80, 1, 0
