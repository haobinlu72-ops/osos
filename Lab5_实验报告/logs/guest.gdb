set pagination off
set confirm off
set architecture riscv:rv64
file bin/kernel
add-symbol-file obj/__user_hello.out
set tcp auto-retry on
set tcp connect-timeout 8
target remote localhost:12455
hbreak *0x800092
continue
echo GUEST before ECALL\n
x/i $pc
info registers pc a0
delete breakpoints
hbreak __alltraps
continue
echo GUEST trap entry after ECALL\n
x/i $pc
p/x $scause
p/x $sepc
delete breakpoints
hbreak *0xffffffffc0205f5e
continue
echo GUEST syscall TrapFrame after epc increment\n
p/x current->tf->cause
p/x current->tf->epc
p/x current->tf->gpr.a0
delete breakpoints
hbreak *0xffffffffc0200dfa
continue
echo GUEST before SRET\n
x/i $pc
info registers pc a0
delete breakpoints
hbreak *0x800096
continue
echo GUEST after SRET\n
x/i $pc
info registers pc a0
detach
