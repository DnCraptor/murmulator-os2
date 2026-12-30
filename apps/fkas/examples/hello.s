@ An application of M-OS without a runtime library:
@   fkas --standalone hello.s -o hello
@   hello
	.code	16
	.comm	count,4
	.section .rodata
text:
	.ascii	"Hello from fkas!\n\000"
	.text
	.align	2
	.global	main
	.thumb_func
main:
	push	{r4, r5, lr}
	ldr	r4, .L3
	ldr	r5, .L3+4
.L1:
	ldr	r0, .L3+8
	ldr	r1, [r4]
	bl	call_via_r1
	ldr	r0, [r5]
	add	r0, r0, #1
	str	r0, [r5]
	cmp	r0, #3
	blt	.L1
	mov	r0, #0
	pop	{r4, r5, pc}
	.align	2
.L3:
	.word	0x10fff1fc @ function 127 of the system table: void gouta(const char*)
	.word	count
	.word	text
	.thumb_func
call_via_r1:
	bx	r1
