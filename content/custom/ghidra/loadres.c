
//==== BattleCoreExtInterface_SetLoadResourceResult @ 000c53ac size 290

void BattleCoreExtInterface_SetLoadResourceResult(int param_1,int param_2,int param_3,uint param_4)

{
  bool bVar1;
  undefined1 uVar2;
  int iVar3;
  void *pvVar4;
  int *piVar5;
  int iVar6;
  int iVar7;
  int *piVar8;
  int iVar9;
  int iVar10;
  
  iVar9 = *(int *)(DAT_000c54d0 + DAT_000c54d4 + 0xc53c0);
  if (iVar9 == 0) {
    return;
  }
  iVar3 = pthread_mutex_lock((pthread_mutex_t *)(iVar9 + 0x60));
  if (iVar3 != 0) {
                    /* WARNING: Subroutine does not return */
    FUN_00141cb8();
  }
  iVar7 = *(int *)(iVar9 + 0x4c);
  iVar3 = iVar9 + 0x48;
  if (iVar7 == 0) {
    iVar10 = iVar3;
  }
  else {
    iVar6 = iVar3;
    do {
      iVar10 = iVar7;
      while (*(int *)(iVar10 + 0x10) < param_1) {
        iVar10 = *(int *)(iVar10 + 0xc);
        if (iVar10 == 0) {
          iVar10 = iVar6;
          goto LAB_000c5404;
        }
      }
      iVar7 = *(int *)(iVar10 + 8);
      iVar6 = iVar10;
    } while (iVar7 != 0);
  }
LAB_000c5404:
  if (iVar10 != iVar3) {
    if (param_1 < *(int *)(iVar10 + 0x10)) {
      iVar10 = iVar3;
    }
    if (iVar10 != iVar3) {
      if (((param_3 == 0) || (param_2 != 0)) || (param_4 == 0)) {
        uVar2 = 1;
      }
      else {
        pvVar4 = operator_new__(param_4);
        piVar5 = operator_new(0x10);
        if (piVar5 != (int *)0x0) {
          *piVar5 = *(int *)(DAT_000c54dc + DAT_000c54d8 + 0xc5442) + 8;
          piVar5[1] = 1;
          piVar5[2] = 1;
          piVar5[3] = (int)pvVar4;
        }
        __aeabi_memcpy(pvVar4,param_3,param_4);
        *(void **)(iVar10 + 0x24) = pvVar4;
        piVar8 = *(int **)(iVar10 + 0x28);
        *(int **)(iVar10 + 0x28) = piVar5;
        if (piVar8 != (int *)0x0) {
          piVar5 = piVar8 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar5);
            iVar3 = *piVar5;
            bVar1 = (bool)hasExclusiveAccess(piVar5);
          } while (!bVar1);
          *piVar5 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar5 = piVar8 + 2;
            (**(code **)(*piVar8 + 8))(piVar8);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar5);
              iVar3 = *piVar5;
              bVar1 = (bool)hasExclusiveAccess(piVar5);
            } while (!bVar1);
            *piVar5 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar8 + 0xc))(piVar8);
            }
          }
        }
        *(uint *)(iVar10 + 0x2c) = param_4;
        uVar2 = 0;
      }
      *(undefined1 *)(iVar10 + 0x30) = uVar2;
      DataMemoryBarrier(0x1b);
      **(undefined1 **)(iVar10 + 0x20) = 1;
    }
  }
  (*(code *)(DAT_0015d604 + 0x15d608))((pthread_mutex_t *)(iVar9 + 0x60));
  return;
}



//==== FUN_00141cb8 @ 00141cb8 size 102

void FUN_00141cb8(int param_1)

{
  int iVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  int iVar5;
  int iVar6;
  undefined1 auStack_28 [4];
  int local_24 [2];
  
  piVar3 = (int *)__cxa_allocate_exception(0x10);
  iVar6 = DAT_00141d3c + 0x141cd2;
  piVar4 = (int *)FUN_0014459c();
  (**(code **)(*piVar4 + 0xc))(local_24,piVar4,param_1);
  FUN_001496a8(piVar3,local_24);
  if (local_24[0] + -0xc != *(int *)(iVar6 + DAT_00141d40)) {
    FUN_00141610(local_24[0] + -0xc,auStack_28);
  }
  iVar2 = DAT_00141d4c;
  iVar1 = DAT_00141d48;
  iVar5 = *(int *)(iVar6 + DAT_00141d44);
  piVar3[2] = param_1;
  piVar3[3] = (int)piVar4;
  *piVar3 = iVar5 + 8;
                    /* WARNING: Subroutine does not return */
  __cxa_throw(piVar3,*(undefined4 *)(iVar6 + iVar1),*(undefined4 *)(iVar6 + iVar2));
}



//==== FUN_00141610 @ 00141610 size 50

void FUN_00141610(void *param_1)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  
  DataMemoryBarrier(0x1f);
  piVar3 = (int *)((int)param_1 + 8);
  do {
    ExclusiveAccess(piVar3);
    iVar2 = *piVar3;
    bVar1 = (bool)hasExclusiveAccess(piVar3);
  } while (!bVar1);
  *piVar3 = iVar2 + -1;
  DataMemoryBarrier(0x1f);
  if (iVar2 < 1) {
    operator_delete(param_1);
    return;
  }
  return;
}



//==== FUN_001496a8 @ 001496a8 size 22

int * FUN_001496a8(int *param_1)

{
  *param_1 = DAT_001496c8 + 0x1496b8;
  FUN_00143d68(param_1 + 1);
  return param_1;
}



//==== FUN_0014459c @ 0014459c size 6

undefined * FUN_0014459c(void)

{
  return &UNK_001445a2 + DAT_001445a4;
}



//==== operator.new[] @ 000d1714 size 56

/* operator new[](unsigned int) */

void * operator_new__(uint param_1)

{
  int iVar1;
  void *local_10;
  void *local_c;
  
  if (*(int *)(DAT_000d1750 + DAT_000d174c + 0xd1724) == 0) {
    iVar1 = posix_memalign(&local_10,0x10,param_1);
    local_c = local_10;
  }
  else {
    iVar1 = posix_memalign(&local_c,0x10,param_1);
  }
  if (iVar1 != 0) {
    local_c = (void *)0x0;
  }
  return local_c;
}



//==== operator.new @ 000d16d4 size 56

/* operator new(unsigned int) */

void * operator_new(uint param_1)

{
  int iVar1;
  void *local_10;
  void *local_c;
  
  if (*(int *)(DAT_000d1710 + DAT_000d170c + 0xd16e4) == 0) {
    iVar1 = posix_memalign(&local_10,0x10,param_1);
    local_c = local_10;
  }
  else {
    iVar1 = posix_memalign(&local_c,0x10,param_1);
  }
  if (iVar1 != 0) {
    local_c = (void *)0x0;
  }
  return local_c;
}



//==== __cxa_throw @ 00147b48 size 124

void __cxa_throw(int param_1,undefined4 param_2,undefined4 param_3)

{
  int iVar1;
  undefined4 uVar2;
  
  iVar1 = __cxa_get_globals();
  *(int *)(iVar1 + 4) = *(int *)(iVar1 + 4) + 1;
  *(undefined4 *)(param_1 + -0x78) = param_2;
  *(undefined4 *)(param_1 + -0x74) = param_3;
  *(undefined4 *)(param_1 + -0x80) = 1;
  uVar2 = std::get_unexpected();
  *(undefined4 *)(param_1 + -0x70) = uVar2;
  uVar2 = std::get_terminate();
  iVar1 = DAT_00147bc4 + 0x147b86;
  *(undefined1 *)(param_1 + -0x58) = 0x47;
  *(undefined1 *)(param_1 + -0x57) = 0x4e;
  *(undefined1 *)(param_1 + -0x56) = 0x55;
  *(undefined1 *)(param_1 + -0x51) = 0;
  *(int *)(param_1 + -0x50) = iVar1;
  *(undefined1 *)(param_1 + -0x55) = 0x43;
  *(undefined1 *)(param_1 + -0x54) = 0x43;
  *(undefined1 *)(param_1 + -0x53) = 0x2b;
  *(undefined1 *)(param_1 + -0x52) = 0x2b;
  *(undefined4 *)(param_1 + -0x6c) = uVar2;
  ___Unwind_RaiseException(param_1 + -0x58);
  __cxa_begin_catch(param_1 + -0x58);
                    /* WARNING: Subroutine does not return */
  std::terminate();
}



//==== FUN_00143d68 @ 00143d68 size 80

int * FUN_00143d68(int *param_1,int *param_2)

{
  bool bVar1;
  int *piVar2;
  int iVar3;
  undefined1 auStack_c [4];
  
  iVar3 = *param_2;
  if (*(int *)(iVar3 + -4) < 0) {
    iVar3 = FUN_001438a4(iVar3 + -0xc,auStack_c,0);
    *param_1 = iVar3;
    return param_1;
  }
  if (iVar3 + -0xc != DAT_00143db8 + 0x143d82) {
    piVar2 = (int *)(iVar3 + -4);
    DataMemoryBarrier(0x1f);
    do {
      ExclusiveAccess(piVar2);
      bVar1 = (bool)hasExclusiveAccess(piVar2);
    } while (!bVar1);
    *piVar2 = *piVar2 + 1;
    DataMemoryBarrier(0x1f);
  }
  *param_1 = iVar3;
  return param_1;
}



//==== __cxa_allocate_exception @ 00146988 size 130

int __cxa_allocate_exception(int param_1)

{
  void *__s;
  int iVar1;
  pthread_mutex_t *__mutex;
  int extraout_r1;
  int extraout_r1_00;
  uint uVar2;
  uint uVar3;
  
  __s = malloc(param_1 + 0x80U);
  if (__s != (void *)0x0) {
LAB_00146998:
    memset(__s,0,0x80);
    return (int)__s + 0x80;
  }
  iVar1 = pthread_mutex_lock((pthread_mutex_t *)(DAT_00146a0c + 0x1469ae));
  if (iVar1 != 0) goto LAB_00146a00;
  if (param_1 + 0x80U < 0x201) {
    uVar3 = 0;
    uVar2 = *(uint *)(DAT_00146a10 + 0x1469bc);
    do {
      if (-1 < (int)(uVar2 << 0x1f)) {
        __mutex = (pthread_mutex_t *)(DAT_00146a1c + 0x1469e8);
        __s = (void *)(DAT_00146a18 + 0x1469e4 + uVar3 * 0x200);
        *(uint *)(DAT_00146a14 + 0x1469e2) =
             *(uint *)(DAT_00146a10 + 0x1469bc) | 1 << (uVar3 & 0xff);
        iVar1 = pthread_mutex_unlock(__mutex);
        if (iVar1 != 0) {
          FUN_0012a53c();
          iVar1 = extraout_r1;
          while (iVar1 != -1) {
            __cxa_end_cleanup();
LAB_00146a00:
            FUN_0012b008();
            iVar1 = extraout_r1_00;
          }
                    /* WARNING: Subroutine does not return */
          __cxa_call_unexpected();
        }
        goto LAB_00146998;
      }
      uVar3 = uVar3 + 1;
      uVar2 = uVar2 >> 1;
    } while (uVar3 != 0x20);
  }
                    /* WARNING: Subroutine does not return */
  std::terminate();
}


