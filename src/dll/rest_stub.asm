; The game's main thread asks for messages (PeekMessageW) each time round while it waits for jobs; r15 is then the group of
; jobs it waits for. That one call goes to restMainWaits(group), all others to our usual peekMessageW.
EXTERN restWaitingPlace:QWORD
EXTERN restPeekMessage:QWORD
EXTERN restMainWaits:PROC
.code
restPeekStub PROC
	mov rax, [rsp]
	cmp rax, restWaitingPlace
	je waiting
	jmp restPeekMessage
waiting:
	mov rcx, r15
	jmp restMainWaits
restPeekStub ENDP
END
