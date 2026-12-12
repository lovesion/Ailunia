/* Adjacent hot paths for the existing -ffunction-sections release build.
   Only ordering is provided. ld's normal script still owns section flags,
   alignment, garbage collection, startup and exception handling. */
.text : {
  *(.text._ZN8MainLoop3runEv)
  *(.text._ZN11Application18currentPollSourcesEv)
  *(.text._ZN*12doAddPollFds*)
  *(.text._ZN*10addPollFds*)
  *(.text._ZN*13pollTimeoutMs*)
  *(.text._ZN12DeferredCall* .text._ZNK12DeferredCall*)
  *(.text._ZN12TimerManager* .text._ZNK12TimerManager*)
  *(.text._ZN7Surface17hasPendingRendersEv .text._ZN7Surface19hasPendingFrameWorkEv)
  *(.text._ZN7Surface19drainPendingRendersEv .text._ZN7Surface21drainPendingFrameWorkEv)
  *(.text._ZN11memory_trim* .text._ZNK11memory_trim*)
}
