set pagination off
set confirm off
break helper_raise_exception if exception == 8 && env->priv == 0 && env->pc == 0x800092
commands
  silent
  printf "HOST ECALL pc=%#lx priv=%lu exception=%u\n", env->pc, env->priv, exception
  bt 2
  continue
end
break helper_sret if env->priv == 1 && env->sepc == 0x800096
commands
  silent
  printf "HOST SRET pc=%#lx priv=%lu sepc=%#lx spp=%lu\n", env->pc, env->priv, env->sepc, (env->mstatus >> 8) & 1
  bt 2
  continue
end
run
