
//==== FUN_000d3af4 @ 000d3af4 size 1784

/* WARNING: Restarted to delay deadcode elimination for space: stack */

uint FUN_000d3af4(int param_1,int *param_2,undefined4 param_3)

{
  code *pcVar1;
  int iVar2;
  undefined4 *puVar3;
  uint uVar4;
  undefined4 uVar5;
  undefined4 uVar6;
  int *piVar7;
  void *pvVar8;
  int iVar9;
  int iVar10;
  code *pcVar11;
  code *pcVar12;
  void *pvVar13;
  code *pcVar14;
  int extraout_r2;
  int extraout_r2_00;
  undefined4 *puVar15;
  int iVar16;
  int iVar17;
  code *pcVar18;
  int iVar19;
  int *piVar20;
  int *piVar21;
  int *piVar22;
  int *piVar23;
  int iVar24;
  bool bVar25;
  undefined8 uVar26;
  undefined8 uVar27;
  uint local_b0;
  undefined1 auStack_98 [8];
  undefined4 *local_90;
  uint local_8c;
  int local_88;
  undefined4 local_84;
  undefined4 local_80;
  undefined4 local_7c;
  undefined4 local_78;
  void *local_74;
  int *local_70;
  int local_6c;
  undefined1 auStack_68 [4];
  int local_64;
  int *local_60;
  int *local_5c;
  int local_58;
  int *local_54;
  code *local_50;
  code *local_4c;
  int local_48;
  int local_44;
  int *local_40;
  int *local_3c;
  int local_38;
  int *local_34;
  code *local_30;
  code *local_2c;
  
  iVar9 = DAT_000d41f0;
  iVar19 = DAT_000d41ec + 0xd3b0a;
  local_44 = DAT_000d41f0 + iVar19 + 8;
  local_40 = (int *)0x0;
  local_3c = (int *)0x0;
  FUN_00143d68(&local_48,*param_2 + 4);
  iVar2 = FUN_00072478(&local_44,&local_48,0x44525000,param_3);
  iVar16 = DAT_000d41f4;
  if ((void *)(local_48 + -0xc) != *(void **)(DAT_000d41f4 + iVar19)) {
    piVar21 = (int *)(local_48 + -4);
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar21);
      iVar19 = *piVar21;
      bVar25 = (bool)hasExclusiveAccess(piVar21);
    } while (!bVar25);
    *piVar21 = iVar19 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar19 < 1) {
      operator_delete((void *)(local_48 + -0xc));
    }
  }
  piVar21 = local_40;
  puVar3 = (undefined4 *)*param_2;
  if (iVar2 != 0) {
    *puVar3 = 2;
    while (((piVar23 = local_40, piVar21 == (int *)0x0 || (1 < piVar21[2] - 3U)) &&
           (*(char *)(param_1 + 0x158) == '\0'))) {
      FUN_00110ca4(8);
    }
    if (local_40 != (int *)0x0) {
      uVar4 = local_40[2];
      bVar25 = uVar4 == 3;
      if (bVar25) {
        uVar4 = (uint)*(byte *)(param_1 + 0x158);
      }
      if (bVar25 && uVar4 == 0) {
        uVar5 = (**(code **)(*local_40 + 0x18))(local_40);
        uVar6 = (**(code **)(*piVar23 + 0x20))(piVar23);
        iVar2 = FUN_000d4d48(uVar5,uVar6);
        if (iVar2 != 0) {
          iVar9 = (**(code **)(*piVar23 + 0x18))(piVar23);
          iVar2 = (**(code **)(*piVar23 + 0x18))(piVar23);
          iVar19 = (**(code **)(*piVar23 + 0x20))(piVar23);
          piVar21 = *(int **)(iVar9 + 0x10);
          FUN_000d4218(*param_2 + 0xc,piVar21);
          piVar23 = (int *)(*(int *)(iVar9 + 0xc) + iVar9 + 4);
          local_b0 = 0;
          if ((piVar23 < (int *)(iVar19 + iVar2)) && (0 < (int)piVar21)) {
            iVar9 = DAT_000d41f8 + 0xd3c9e;
            iVar10 = DAT_000d41fc + iVar9;
            pcVar11 = (code *)(DAT_000d4200 + iVar9);
            pcVar12 = (code *)(DAT_000d4204 + iVar9);
            pvVar13 = *(void **)(iVar16 + iVar9);
            iVar9 = *(int *)(DAT_000d4208 + iVar9);
            local_b0 = 0;
            do {
              if (piVar23[1] == 0x72657364) {
                iVar24 = piVar23[3];
                uVar5 = *(undefined4 *)(param_1 + 0x24);
                iVar16 = *(int *)(param_1 + 0x20);
                uVar26 = __umodsi3(iVar24,uVar5);
                pcVar14 = (code *)((ulonglong)uVar26 >> 0x20);
                piVar7 = *(int **)(iVar16 + (int)uVar26 * 4);
                if (piVar7 != (int *)0x0) {
                  iVar17 = ((int *)*piVar7)[1];
                  iVar16 = extraout_r2;
                  piVar20 = (int *)*piVar7;
                  piVar22 = piVar21;
                  do {
                    if (iVar24 == iVar17) {
                      if (piVar7 != (int *)0x0) {
                        piVar22 = (int *)*piVar7;
                      }
                      if (piVar7 != (int *)0x0 && piVar22 != (int *)0x0) {
                        local_50 = (code *)0x0;
                        local_30 = (code *)0x0;
                        pcVar18 = (code *)piVar22[4];
                        if (pcVar18 != (code *)0x0) {
                          local_2c = (code *)piVar22[5];
                          local_30 = pcVar18;
                          (*pcVar18)(&local_38,piVar22 + 2,2);
                          pcVar14 = local_2c;
                          iVar16 = local_38;
                          piVar20 = local_34;
                        }
                        pcVar18 = local_50;
                        local_34 = local_54;
                        local_38 = local_58;
                        local_2c = local_4c;
                        local_58 = iVar16;
                        local_54 = piVar20;
                        pcVar1 = local_30;
                        local_4c = pcVar14;
                        pcVar14 = local_50;
                        if (local_50 != (code *)0x0) {
                          pcVar14 = local_50;
                          local_50 = local_30;
                          local_30 = pcVar14;
                          (*pcVar18)(&local_38,&local_38,3);
                          pcVar1 = local_50;
                          pcVar14 = local_30;
                        }
                        local_30 = pcVar14;
                        local_50 = pcVar1;
                        if (local_50 == (code *)0x0) {
                    /* WARNING: Subroutine does not return */
                          FUN_00141df0();
                        }
                        goto LAB_000d3d50;
                      }
                      break;
                    }
                    piVar22 = (int *)*piVar20;
                    if (piVar22 == (int *)0x0) break;
                    iVar17 = piVar22[1];
                    uVar27 = __umodsi3(iVar17,uVar5);
                    pcVar14 = (code *)((ulonglong)uVar27 >> 0x20);
                    piVar7 = piVar20;
                    iVar16 = extraout_r2_00;
                    piVar20 = piVar22;
                  } while ((int)uVar27 == (int)uVar26);
                }
                local_54 = local_34;
                local_58 = iVar10;
                local_50 = pcVar11;
                local_4c = pcVar12;
                local_38 = iVar10;
LAB_000d3d50:
                (*local_4c)(&local_60,&local_58);
                piVar7 = local_60;
                local_60[1] = piVar23[3];
                FUN_001443c4(&local_64,piVar23 + 6,auStack_68);
                FUN_0014298c(piVar7 + 3,&local_64);
                if ((void *)(local_64 + -0xc) != pvVar13) {
                  piVar7 = (int *)(local_64 + -4);
                  DataMemoryBarrier(0x1b);
                  do {
                    ExclusiveAccess(piVar7);
                    iVar16 = *piVar7;
                    bVar25 = (bool)hasExclusiveAccess(piVar7);
                  } while (!bVar25);
                  *piVar7 = iVar16 + -1;
                  DataMemoryBarrier(0x1b);
                  if (iVar16 < 1) {
                    operator_delete((void *)(local_64 + -0xc));
                  }
                }
                iVar16 = (int)piVar23 + (*(int *)(local_60[3] + -0xc) + 0x1cU & 0xfffffffc);
                pvVar8 = operator_new__(piVar23[5]);
                piVar7 = operator_new(0x10);
                if (piVar7 != (int *)0x0) {
                  *piVar7 = iVar9 + 8;
                  piVar7[1] = 1;
                  piVar7[2] = 1;
                  piVar7[3] = (int)pvVar8;
                }
                if (piVar23[4] == piVar23[5]) {
                  __aeabi_memcpy(pvVar8,iVar16);
LAB_000d3e34:
                  uVar5 = crc32(0,0,0);
                  iVar16 = crc32(uVar5,pvVar8,piVar23[5]);
                  if (iVar16 == *piVar23) {
                    local_74 = pvVar8;
                    local_70 = piVar7;
                    uVar4 = (**(code **)(*local_60 + 0xc))(local_60,&local_74,piVar23[5]);
                    piVar7 = local_70;
                    if (local_70 != (int *)0x0) {
                      piVar22 = local_70 + 1;
                      DataMemoryBarrier(0x1b);
                      do {
                        ExclusiveAccess(piVar22);
                        iVar16 = *piVar22;
                        bVar25 = (bool)hasExclusiveAccess(piVar22);
                      } while (!bVar25);
                      *piVar22 = iVar16 + -1;
                      DataMemoryBarrier(0x1b);
                      if (iVar16 == 1) {
                        piVar22 = local_70 + 2;
                        (**(code **)(*local_70 + 8))(local_70);
                        DataMemoryBarrier(0x1b);
                        do {
                          ExclusiveAccess(piVar22);
                          iVar16 = *piVar22;
                          bVar25 = (bool)hasExclusiveAccess(piVar22);
                        } while (!bVar25);
                        *piVar22 = iVar16 + -1;
                        DataMemoryBarrier(0x1b);
                        if (iVar16 == 1) {
                          (**(code **)(*piVar7 + 0xc))(piVar7);
                        }
                      }
                    }
                    piVar7 = local_5c;
                    iVar16 = 4;
                    if (uVar4 != 0) {
                      iVar16 = 3;
                    }
                    local_60[2] = iVar16;
                    iVar16 = *param_2;
                    local_b0 = local_b0 | uVar4 ^ 1;
                    puVar3 = *(undefined4 **)(iVar16 + 0x10);
                    if (puVar3 == *(undefined4 **)(iVar16 + 0x14)) {
                      FUN_000d44d0(iVar16 + 0xc,&local_60);
                      piVar21 = (int *)((int)piVar21 + -1);
                    }
                    else {
                      if (puVar3 == (undefined4 *)0x0) {
                        iVar24 = 0;
                      }
                      else {
                        *puVar3 = local_60;
                        puVar3[1] = 0;
                        local_5c = (int *)0x0;
                        puVar3[1] = piVar7;
                        local_60 = (int *)0x0;
                        iVar24 = *(int *)(iVar16 + 0x10);
                      }
                      *(int *)(iVar16 + 0x10) = iVar24 + 8;
                      piVar21 = (int *)((int)piVar21 + -1);
                    }
                  }
                  else if (piVar7 != (int *)0x0) {
                    piVar22 = piVar7 + 1;
                    DataMemoryBarrier(0x1b);
                    do {
                      ExclusiveAccess(piVar22);
                      iVar16 = *piVar22;
                      bVar25 = (bool)hasExclusiveAccess(piVar22);
                    } while (!bVar25);
                    *piVar22 = iVar16 + -1;
                    DataMemoryBarrier(0x1b);
                    if (iVar16 == 1) {
                      piVar22 = piVar7 + 2;
                      (**(code **)(*piVar7 + 8))(piVar7);
                      DataMemoryBarrier(0x1b);
                      do {
                        ExclusiveAccess(piVar22);
                        iVar16 = *piVar22;
                        bVar25 = (bool)hasExclusiveAccess(piVar22);
                      } while (!bVar25);
                      *piVar22 = iVar16 + -1;
                      goto LAB_000d3f42;
                    }
                  }
                }
                else {
                  local_6c = piVar23[5];
                  iVar16 = uncompress(pvVar8,&local_6c,iVar16,piVar23[4]);
                  if (iVar16 == 0) goto LAB_000d3e34;
                  if (piVar7 != (int *)0x0) {
                    piVar22 = piVar7 + 1;
                    DataMemoryBarrier(0x1b);
                    do {
                      ExclusiveAccess(piVar22);
                      iVar16 = *piVar22;
                      bVar25 = (bool)hasExclusiveAccess(piVar22);
                    } while (!bVar25);
                    *piVar22 = iVar16 + -1;
                    DataMemoryBarrier(0x1b);
                    if (iVar16 != 1) goto LAB_000d3fca;
                    piVar22 = piVar7 + 2;
                    (**(code **)(*piVar7 + 8))(piVar7);
                    DataMemoryBarrier(0x1b);
                    do {
                      ExclusiveAccess(piVar22);
                      iVar16 = *piVar22;
                      bVar25 = (bool)hasExclusiveAccess(piVar22);
                    } while (!bVar25);
                    *piVar22 = iVar16 + -1;
LAB_000d3f42:
                    DataMemoryBarrier(0x1b);
                    if (iVar16 == 1) {
                      (**(code **)(*piVar7 + 0xc))(piVar7);
                    }
                  }
                }
LAB_000d3fca:
                piVar7 = local_5c;
                if (local_5c != (int *)0x0) {
                  piVar22 = local_5c + 1;
                  DataMemoryBarrier(0x1b);
                  do {
                    ExclusiveAccess(piVar22);
                    iVar16 = *piVar22;
                    bVar25 = (bool)hasExclusiveAccess(piVar22);
                  } while (!bVar25);
                  *piVar22 = iVar16 + -1;
                  DataMemoryBarrier(0x1b);
                  if (iVar16 == 1) {
                    piVar22 = local_5c + 2;
                    (**(code **)(*local_5c + 8))(local_5c);
                    DataMemoryBarrier(0x1b);
                    do {
                      ExclusiveAccess(piVar22);
                      iVar16 = *piVar22;
                      bVar25 = (bool)hasExclusiveAccess(piVar22);
                    } while (!bVar25);
                    *piVar22 = iVar16 + -1;
                    DataMemoryBarrier(0x1b);
                    if (iVar16 == 1) {
                      (**(code **)(*piVar7 + 0xc))(piVar7);
                    }
                  }
                }
                if (local_50 != (code *)0x0) {
                  (*local_50)(&local_58,&local_58,3);
                }
              }
              piVar23 = (int *)((int)piVar23 + piVar23[2]);
            } while ((piVar23 < (int *)(iVar19 + iVar2)) && (0 < (int)piVar21));
          }
          iVar9 = pthread_mutex_lock((pthread_mutex_t *)(param_1 + 0xb0));
          if (iVar9 != 0) {
                    /* WARNING: Subroutine does not return */
            FUN_00141cb8();
          }
          piVar21 = *(int **)(*param_2 + 0x10);
          piVar23 = *(int **)(*param_2 + 0xc);
          if (piVar23 != piVar21) {
            do {
              iVar9 = *piVar23;
              if (*(int *)(iVar9 + 8) == 3) {
                uVar5 = *(undefined4 *)(param_1 + 0x40);
                iVar19 = *(int *)(param_1 + 0x3c);
                iVar16 = *(int *)(iVar9 + 4);
                iVar2 = __umodsi3(iVar16,uVar5);
                piVar7 = *(int **)(iVar19 + iVar2 * 4);
                if (piVar7 != (int *)0x0) {
                  iVar19 = ((int *)*piVar7)[1];
                  piVar22 = (int *)*piVar7;
                  do {
                    if (iVar16 == iVar19) {
                      if (piVar7 != (int *)0x0) {
                        iVar16 = *piVar7;
                      }
                      if (piVar7 != (int *)0x0 && iVar16 != 0) goto LAB_000d419c;
                      break;
                    }
                    piVar20 = (int *)*piVar22;
                    if (piVar20 == (int *)0x0) break;
                    iVar19 = piVar20[1];
                    iVar10 = __umodsi3(iVar19,uVar5);
                    piVar7 = piVar22;
                    piVar22 = piVar20;
                  } while (iVar10 == iVar2);
                }
                local_88 = 0;
                local_84 = 0;
                local_80 = 0x3f800000;
                local_7c = 0;
                local_8c = FUN_00142178(&local_80,10);
                if (local_8c == 1) {
                  local_78 = 0;
                  local_90 = &local_78;
                }
                else {
                  if (0x3fffffff < local_8c) {
                    /* WARNING: Subroutine does not return */
                    FUN_00141674();
                  }
                  uVar4 = local_8c << 2;
                  puVar3 = operator_new(uVar4);
                  __aeabi_memset(puVar3,uVar4,0);
                  local_90 = puVar3;
                }
                puVar3 = operator_new(0x24);
                if (puVar3 != (undefined4 *)0x0) {
                  *puVar3 = 0;
                }
                uVar5 = *(undefined4 *)(iVar9 + 4);
                puVar3[1] = uVar5;
                puVar3[2] = local_90;
                puVar3[3] = local_8c;
                puVar3[4] = local_88;
                puVar3[5] = local_84;
                puVar3[7] = local_7c;
                puVar3[6] = local_80;
                puVar15 = local_90;
                if (local_90 == &local_78) {
                  puVar15 = puVar3 + 8;
                  puVar3[2] = puVar15;
                  puVar3[8] = local_78;
                }
                if (local_88 != 0) {
                  iVar9 = __umodsi3(*(undefined4 *)(local_88 + 0x10));
                  puVar15[iVar9] = puVar3 + 4;
                  uVar5 = puVar3[1];
                }
                local_7c = 0;
                local_8c = 1;
                local_78 = 0;
                local_88 = 0;
                local_84 = 0;
                local_90 = &local_78;
                iVar16 = FUN_00061fcc(param_1 + 0x3c,0,uVar5,puVar3);
                FUN_00061f00(&local_90);
                if ((local_90 != (undefined4 *)0x0) && (local_90 != &local_78)) {
                  operator_delete(local_90);
                }
LAB_000d419c:
                FUN_000d4340(auStack_98,iVar16 + 8,*piVar23 + 0xc,piVar23);
              }
              piVar23 = piVar23 + 2;
            } while (piVar23 != piVar21);
          }
          pthread_mutex_unlock((pthread_mutex_t *)(param_1 + 0xb0));
          iVar9 = DAT_000d41f0;
          uVar5 = 3;
          uVar4 = local_b0 ^ 1;
          if ((local_b0 & 1) != 0) {
            uVar5 = 4;
          }
          *(undefined4 *)*param_2 = uVar5;
          goto LAB_000d3b8e;
        }
      }
    }
    puVar3 = (undefined4 *)*param_2;
  }
  uVar4 = 0;
  *puVar3 = 4;
LAB_000d3b8e:
  local_44 = DAT_000d420c + iVar9 + 0xd3b9e;
  FUN_000338f8(&local_44);
  piVar21 = local_3c;
  if (local_3c != (int *)0x0) {
    piVar23 = local_3c + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar23);
      iVar9 = *piVar23;
      bVar25 = (bool)hasExclusiveAccess(piVar23);
    } while (!bVar25);
    *piVar23 = iVar9 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar9 == 1) {
      piVar23 = local_3c + 2;
      (**(code **)(*local_3c + 8))(local_3c);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar23);
        iVar9 = *piVar23;
        bVar25 = (bool)hasExclusiveAccess(piVar23);
      } while (!bVar25);
      *piVar23 = iVar9 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar9 == 1) {
        (**(code **)(*piVar21 + 0xc))(piVar21);
      }
    }
  }
  return uVar4 & 1;
}



//==== FUN_000d4d48 @ 000d4d48 size 222

void FUN_000d4d48(int *param_1,int param_2)

{
  int iVar1;
  undefined4 uVar2;
  int iVar3;
  int iVar4;
  undefined1 auStack_b8 [4];
  undefined4 local_b4;
  int iStack_b0;
  int local_ac;
  int local_a8;
  int local_24;
  
  iVar3 = DAT_000d4e2c;
  local_24 = **(int **)(DAT_000d4e2c + DAT_000d4e28 + 0xd4d5a);
  if (((param_1 != (int *)0x0 && param_2 != 0) && (*param_1 == 0x44525046)) &&
     (param_1[2] != 0x66686472)) {
    __aeabi_memcpy(auStack_b8,param_1,0x94);
    iVar1 = FUN_000d4e34(&local_b4,&local_24,param_1 + 5);
    if ((iVar1 != 0) && (iStack_b0 == 0x66686472)) {
      param_1[3] = local_ac;
      *(ulonglong *)(param_1 + 1) = CONCAT44(0x66686472,local_b4);
      param_1[4] = local_a8;
      iVar4 = param_1[3];
      uVar2 = crc32(0,0,0);
      iVar1 = crc32(uVar2,param_1 + 4,0x84);
      if (iVar1 == param_1[1]) {
        iVar1 = (int)param_1 + iVar4 + 4;
        iVar4 = param_1[4] + 1;
        do {
          iVar4 = iVar4 + -1;
          if (iVar4 < 1) break;
          iVar1 = FUN_000d4e34(iVar1,param_2 + (int)param_1,param_1 + 5);
        } while (iVar1 != 0);
      }
    }
  }
  iVar3 = **(int **)(iVar3 + DAT_000d4e30 + 0xd4e10) - local_24;
  if (iVar3 != 0) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(iVar3);
  }
  return;
}



//==== FUN_000d4614 @ 000d4614 size 12

void FUN_000d4614(undefined4 param_1,undefined4 *param_2)

{
  (*(code *)*param_2)();
  return;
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



//==== FUN_000338f8 @ 000338f8 size 220

void FUN_000338f8(int param_1)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  undefined4 local_20;
  int *local_1c;
  
  iVar2 = **(int **)(DAT_000339d8 + DAT_000339d4 + 0x33908);
  if (iVar2 != 0) {
    local_20 = *(undefined4 *)(param_1 + 4);
    local_1c = *(int **)(param_1 + 8);
    *(undefined4 *)(param_1 + 8) = 0;
    *(undefined4 *)(param_1 + 4) = 0;
    FUN_000d3064(iVar2,&local_20);
    piVar4 = local_1c;
    if (local_1c != (int *)0x0) {
      piVar3 = local_1c + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar3);
        iVar2 = *piVar3;
        bVar1 = (bool)hasExclusiveAccess(piVar3);
      } while (!bVar1);
      *piVar3 = iVar2 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar2 == 1) {
        piVar3 = local_1c + 2;
        (**(code **)(*local_1c + 8))(local_1c);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar3);
          iVar2 = *piVar3;
          bVar1 = (bool)hasExclusiveAccess(piVar3);
        } while (!bVar1);
        *piVar3 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          (**(code **)(*piVar4 + 0xc))(piVar4);
        }
      }
    }
  }
  *(undefined4 *)(param_1 + 4) = 0;
  piVar4 = *(int **)(param_1 + 8);
  *(undefined4 *)(param_1 + 8) = 0;
  if (piVar4 != (int *)0x0) {
    piVar3 = piVar4 + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar3);
      iVar2 = *piVar3;
      bVar1 = (bool)hasExclusiveAccess(piVar3);
    } while (!bVar1);
    *piVar3 = iVar2 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar2 == 1) {
      piVar3 = piVar4 + 2;
      (**(code **)(*piVar4 + 8))(piVar4);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar3);
        iVar2 = *piVar3;
        bVar1 = (bool)hasExclusiveAccess(piVar3);
      } while (!bVar1);
      *piVar3 = iVar2 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar2 == 1) {
        (**(code **)(*piVar4 + 0xc))(piVar4);
      }
    }
  }
  return;
}



//==== FUN_00061fcc @ 00061fcc size 324

int * FUN_00061fcc(int *param_1,int *param_2,undefined4 param_3,int *param_4)

{
  int iVar1;
  int *piVar2;
  int iVar3;
  int iVar4;
  int iVar5;
  int iVar6;
  int *piVar7;
  int *piVar8;
  int *piVar9;
  char local_2c [4];
  undefined4 local_28;
  
  FUN_0014220c(local_2c,param_1 + 4,param_1[1],param_1[3],1);
  if (local_2c[0] != '\0') {
    FUN_00062110(param_1,local_28);
  }
  iVar6 = param_1[1];
  iVar1 = __umodsi3(param_3,iVar6);
  if ((param_2 == (int *)0x0) || (param_4[1] != param_2[1])) {
    piVar9 = *(int **)(*param_1 + iVar1 * 4);
    if (piVar9 != (int *)0x0) {
      iVar5 = param_4[1];
      iVar4 = ((int *)*piVar9)[1];
      piVar2 = piVar9;
      piVar8 = (int *)*piVar9;
      do {
        if (iVar5 == iVar4) goto LAB_00062068;
        piVar7 = (int *)*piVar8;
        if (piVar7 == (int *)0x0) break;
        iVar4 = piVar7[1];
        iVar3 = __umodsi3(iVar4,iVar6);
        piVar2 = piVar8;
        piVar8 = piVar7;
      } while (iVar3 == iVar1);
      goto LAB_000620b0;
    }
  }
  else {
    piVar2 = param_2;
LAB_00062068:
    if (piVar2 != (int *)0x0) {
      *param_4 = *piVar2;
      *piVar2 = (int)param_4;
      if ((((piVar2 == param_2) && (*param_4 != 0)) &&
          (iVar6 = *(int *)(*param_4 + 4), param_4[1] != iVar6)) &&
         (iVar6 = __umodsi3(iVar6,param_1[1]), iVar6 != iVar1)) {
        *(int **)(*param_1 + iVar6 * 4) = param_4;
      }
      goto LAB_000620fe;
    }
    piVar9 = *(int **)(*param_1 + iVar1 * 4);
LAB_000620b0:
    if (piVar9 != (int *)0x0) {
      *param_4 = *piVar9;
      **(undefined4 **)(*param_1 + iVar1 * 4) = param_4;
      goto LAB_000620fe;
    }
  }
  piVar9 = param_1 + 2;
  *param_4 = *piVar9;
  *piVar9 = (int)param_4;
  if (*param_4 != 0) {
    iVar4 = *param_1;
    iVar6 = __umodsi3(*(undefined4 *)(*param_4 + 4),param_1[1]);
    *(int **)(iVar4 + iVar6 * 4) = param_4;
  }
  *(int **)(*param_1 + iVar1 * 4) = piVar9;
LAB_000620fe:
  param_1[3] = param_1[3] + 1;
  return param_4;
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



//==== FUN_00141674 @ 00141674 size 36

void FUN_00141674(void)

{
  int *piVar1;
  undefined4 uVar2;
  undefined4 uVar3;
  
  piVar1 = (int *)__cxa_allocate_exception(4);
  uVar2 = *(undefined4 *)(DAT_0014169c + 0x14168e);
  uVar3 = *(undefined4 *)(DAT_001416a0 + 0x141692);
  *piVar1 = *(int *)(DAT_00141698 + 0x141688) + 8;
                    /* WARNING: Subroutine does not return */
  __cxa_throw(piVar1,uVar2,uVar3);
}



//==== _M_destroy @ 000c5514 size 4

/* std::_Sp_counted_deleter<unsigned char*, std::default_delete<unsigned char []>,
   std::allocator<void>, (__gnu_cxx::_Lock_policy)2>::_M_destroy() */

void __thiscall
std::
_Sp_counted_deleter<unsigned_char*,std::default_delete<unsigned_char[]>,std::allocator<void>,(__gnu_cxx::_Lock_policy)2>
::_M_destroy(_Sp_counted_deleter<unsigned_char*,std::default_delete<unsigned_char[]>,std::allocator<void>,(__gnu_cxx::_Lock_policy)2>
             *this)

{
  operator_delete(this);
  return;
}



//==== FUN_00142178 @ 00142178 size 138

uint FUN_00142178(int param_1,uint param_2)

{
  int iVar1;
  undefined4 extraout_r0;
  undefined4 extraout_r1;
  int iVar2;
  int iVar3;
  uint *puVar4;
  uint uVar5;
  uint in_fpscr;
  double in_d0;
  
  if (param_2 < 0xc) {
    uVar5 = (uint)*(byte *)(DAT_00142208 + 0x1421f4 + param_2);
    VectorSignedToFloat(uVar5,(byte)(in_fpscr >> 0x16) & 3);
  }
  else {
    iVar1 = 0xfb;
    puVar4 = (uint *)(DAT_00142204 + 0x14219c);
    do {
      iVar2 = iVar1 >> 1;
      iVar3 = iVar2;
      if (puVar4[iVar2] < param_2) {
        iVar3 = iVar1;
      }
      else {
        while( true ) {
          iVar2 = iVar3 >> 1;
          if (iVar3 < 1) goto LAB_001421ac;
          if (puVar4[iVar2] < param_2) break;
          iVar3 = iVar2;
        }
      }
      puVar4 = puVar4 + iVar2 + 1;
      iVar1 = (iVar3 - iVar2) + -1;
    } while (0 < iVar1);
LAB_001421ac:
    uVar5 = *puVar4;
    VectorUnsignedToFloat(uVar5,(byte)(in_fpscr >> 0x16) & 3);
  }
  ceil(in_d0);
  *(uint *)(param_1 + 4) =
       (uint)(0.0 < (double)CONCAT44(extraout_r1,extraout_r0)) *
       (int)(longlong)(double)CONCAT44(extraout_r1,extraout_r0);
  return uVar5;
}



//==== FUN_001443c4 @ 001443c4 size 40

undefined4 * FUN_001443c4(undefined4 *param_1,char *param_2,undefined4 param_3)

{
  size_t sVar1;
  undefined4 uVar2;
  char *pcVar3;
  
  pcVar3 = (char *)0xffffffff;
  if (param_2 != (char *)0x0) {
    sVar1 = strlen(param_2);
    pcVar3 = param_2 + sVar1;
  }
  uVar2 = FUN_001440bc(param_2,pcVar3,param_3,0);
  *param_1 = uVar2;
  return param_1;
}



//==== FUN_00141df0 @ 00141df0 size 36

void FUN_00141df0(void)

{
  int *piVar1;
  undefined4 uVar2;
  undefined4 uVar3;
  
  piVar1 = (int *)__cxa_allocate_exception(4);
  uVar2 = *(undefined4 *)(DAT_00141e18 + 0x141e0a);
  uVar3 = *(undefined4 *)(DAT_00141e1c + 0x141e0e);
  *piVar1 = *(int *)(DAT_00141e14 + 0x141e04) + 8;
                    /* WARNING: Subroutine does not return */
  __cxa_throw(piVar1,uVar2,uVar3);
}



//==== FUN_000d4218 @ 000d4218 size 254

void FUN_000d4218(int *param_1,uint param_2)

{
  bool bVar1;
  void *pvVar2;
  undefined4 *puVar3;
  int *piVar4;
  int iVar5;
  undefined4 *puVar6;
  undefined4 uVar7;
  int *piVar8;
  undefined4 *puVar9;
  void *pvVar10;
  undefined4 *puVar11;
  void *pvVar12;
  
  if (0x1fffffff < param_2) {
                    /* WARNING: Subroutine does not return */
    FUN_00141890(DAT_000d4318 + 0xd4312 + DAT_000d431c);
  }
  puVar9 = (undefined4 *)*param_1;
  if ((uint)(param_1[2] - (int)puVar9 >> 3) < param_2) {
    puVar11 = (undefined4 *)param_1[1];
    if (param_2 == 0) {
      pvVar2 = (void *)0x0;
    }
    else {
      pvVar2 = operator_new(param_2 << 3);
    }
    if (puVar9 != puVar11) {
      puVar3 = (undefined4 *)((int)pvVar2 + 4);
      puVar6 = puVar9;
      do {
        if (puVar3 != (undefined4 *)0x4) {
          puVar3[-1] = *puVar6;
          *puVar3 = 0;
          uVar7 = puVar6[1];
          puVar6[1] = 0;
          *puVar3 = uVar7;
          *puVar6 = 0;
        }
        puVar6 = puVar6 + 2;
        puVar3 = puVar3 + 2;
      } while (puVar11 != puVar6);
    }
    pvVar12 = (void *)*param_1;
    pvVar10 = (void *)param_1[1];
    if (pvVar12 != pvVar10) {
      do {
        piVar8 = *(int **)((int)pvVar12 + 4);
        if (piVar8 != (int *)0x0) {
          piVar4 = piVar8 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar8 + 2;
            (**(code **)(*piVar8 + 8))(piVar8);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar8 + 0xc))(piVar8);
            }
          }
        }
        pvVar12 = (void *)((int)pvVar12 + 8);
      } while (pvVar12 != pvVar10);
      pvVar12 = (void *)*param_1;
    }
    if (pvVar12 != (void *)0x0) {
      operator_delete(pvVar12);
    }
    *param_1 = (int)pvVar2;
    param_1[1] = (int)((int)pvVar2 + ((int)puVar11 - (int)puVar9 >> 3) * 8);
    param_1[2] = (int)((int)pvVar2 + param_2 * 8);
  }
  return;
}



//==== FUN_0014298c @ 0014298c size 44

void FUN_0014298c(int *param_1,int *param_2)

{
  int iVar1;
  int iVar2;
  
  iVar1 = *param_1;
  if (*(int *)(iVar1 + -4) < 0) {
    *(undefined4 *)(iVar1 + -4) = 0;
  }
  iVar2 = *param_2;
  if (*(int *)(iVar2 + -4) < 0) {
    *(undefined4 *)(iVar2 + -4) = 0;
  }
  *param_1 = iVar2;
  *param_2 = iVar1;
  return;
}



//==== FUN_00061f00 @ 00061f00 size 196

void FUN_00061f00(undefined4 *param_1)

{
  bool bVar1;
  int *piVar2;
  void *pvVar3;
  int iVar4;
  int *piVar5;
  undefined4 *puVar6;
  void *pvVar7;
  void *pvVar8;
  
  if ((void *)param_1[2] != (void *)0x0) {
    pvVar8 = *(void **)(DAT_00061fc8 + DAT_00061fc4 + 0x61f1c);
    puVar6 = (void *)param_1[2];
    do {
      piVar5 = (int *)puVar6[3];
      pvVar7 = (void *)*puVar6;
      if (piVar5 != (int *)0x0) {
        piVar2 = piVar5 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar4 = *piVar2;
          bVar1 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar1);
        *piVar2 = iVar4 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar4 == 1) {
          piVar2 = piVar5 + 2;
          (**(code **)(*piVar5 + 8))(piVar5);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar2);
            iVar4 = *piVar2;
            bVar1 = (bool)hasExclusiveAccess(piVar2);
          } while (!bVar1);
          *piVar2 = iVar4 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar4 == 1) {
            (**(code **)(*piVar5 + 0xc))(piVar5);
          }
        }
      }
      pvVar3 = (void *)(puVar6[1] + -0xc);
      if (pvVar3 != pvVar8) {
        piVar5 = (int *)(puVar6[1] + -4);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar5);
          iVar4 = *piVar5;
          bVar1 = (bool)hasExclusiveAccess(piVar5);
        } while (!bVar1);
        *piVar5 = iVar4 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar4 < 1) {
          operator_delete(pvVar3);
        }
      }
      operator_delete(puVar6);
      puVar6 = pvVar7;
    } while (pvVar7 != (void *)0x0);
  }
  __aeabi_memset(*param_1,param_1[1] << 2,0);
  *(undefined8 *)(param_1 + 2) = 0;
  return;
}



//==== _M_dispose @ 000c5508 size 12

/* std::_Sp_counted_deleter<unsigned char*, std::default_delete<unsigned char []>,
   std::allocator<void>, (__gnu_cxx::_Lock_policy)2>::_M_dispose() */

void __thiscall
std::
_Sp_counted_deleter<unsigned_char*,std::default_delete<unsigned_char[]>,std::allocator<void>,(__gnu_cxx::_Lock_policy)2>
::_M_dispose(_Sp_counted_deleter<unsigned_char*,std::default_delete<unsigned_char[]>,std::allocator<void>,(__gnu_cxx::_Lock_policy)2>
             *this)

{
  if (*(int *)(this + 0xc) == 0) {
    return;
  }
                    /* WARNING: Could not recover jumptable at 0x0015d7b0. Too many branches */
                    /* WARNING: Treating indirect jump as call */
  (*(code *)(DAT_0015d7b4 + 0x15d7b8))();
  return;
}



//==== FUN_00072478 @ 00072478 size 330

undefined4 FUN_00072478(int param_1,undefined4 param_2,undefined4 param_3,undefined4 param_4)

{
  bool bVar1;
  undefined4 uVar2;
  int *piVar3;
  int iVar4;
  int iVar5;
  int *piVar6;
  undefined4 local_30;
  int *local_2c;
  undefined4 local_28;
  int *local_24;
  
  iVar5 = **(int **)(DAT_000725c8 + DAT_000725c4 + 0x7248a);
  uVar2 = 0;
  if (iVar5 != 0) {
    local_28 = *(undefined4 *)(param_1 + 4);
    local_24 = *(int **)(param_1 + 8);
    *(undefined4 *)(param_1 + 8) = 0;
    *(undefined4 *)(param_1 + 4) = 0;
    FUN_000d3064(iVar5,&local_28);
    piVar3 = local_24;
    if (local_24 != (int *)0x0) {
      piVar6 = local_24 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar6);
        iVar4 = *piVar6;
        bVar1 = (bool)hasExclusiveAccess(piVar6);
      } while (!bVar1);
      *piVar6 = iVar4 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar4 == 1) {
        piVar6 = local_24 + 2;
        (**(code **)(*local_24 + 8))(local_24);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar6);
          iVar4 = *piVar6;
          bVar1 = (bool)hasExclusiveAccess(piVar6);
        } while (!bVar1);
        *piVar6 = iVar4 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar4 == 1) {
          (**(code **)(*piVar3 + 0xc))(piVar3);
        }
      }
    }
    FUN_00073584(&local_30,iVar5,param_3,param_2,param_4);
    piVar3 = local_2c;
    uVar2 = local_30;
    local_2c = (int *)0x0;
    local_30 = 0;
    *(undefined4 *)(param_1 + 4) = uVar2;
    piVar6 = *(int **)(param_1 + 8);
    *(int **)(param_1 + 8) = piVar3;
    if (piVar6 != (int *)0x0) {
      piVar3 = piVar6 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar3);
        iVar5 = *piVar3;
        bVar1 = (bool)hasExclusiveAccess(piVar3);
      } while (!bVar1);
      *piVar3 = iVar5 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar5 == 1) {
        piVar3 = piVar6 + 2;
        (**(code **)(*piVar6 + 8))(piVar6);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar3);
          iVar5 = *piVar3;
          bVar1 = (bool)hasExclusiveAccess(piVar3);
        } while (!bVar1);
        *piVar3 = iVar5 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar5 == 1) {
          (**(code **)(*piVar6 + 0xc))(piVar6);
        }
      }
    }
    piVar3 = local_2c;
    if (local_2c != (int *)0x0) {
      piVar6 = local_2c + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar6);
        iVar5 = *piVar6;
        bVar1 = (bool)hasExclusiveAccess(piVar6);
      } while (!bVar1);
      *piVar6 = iVar5 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar5 == 1) {
        piVar6 = local_2c + 2;
        (**(code **)(*local_2c + 8))(local_2c);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar6);
          iVar5 = *piVar6;
          bVar1 = (bool)hasExclusiveAccess(piVar6);
        } while (!bVar1);
        *piVar6 = iVar5 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar5 == 1) {
          (**(code **)(*piVar3 + 0xc))(piVar3);
        }
      }
    }
    uVar2 = 0;
    if (*(int *)(param_1 + 4) != 0) {
      uVar2 = 1;
    }
  }
  return uVar2;
}



//==== FUN_000d4340 @ 000d4340 size 390

void FUN_000d4340(int *param_1,int *param_2,undefined4 param_3,undefined4 *param_4)

{
  bool bVar1;
  undefined1 uVar2;
  undefined4 *puVar3;
  undefined4 uVar4;
  int *piVar5;
  int iVar6;
  int iVar7;
  void *pvVar8;
  int iVar9;
  int *piVar10;
  int iVar11;
  void *__s1;
  int iVar12;
  int *piVar13;
  int *piVar14;
  
  puVar3 = operator_new(0x14);
  if (puVar3 != (undefined4 *)0x0) {
    *puVar3 = 0;
  }
  piVar10 = puVar3 + 1;
  FUN_00143d68(piVar10,param_3);
  uVar4 = *param_4;
  puVar3[2] = uVar4;
  iVar9 = param_4[1];
  puVar3[3] = iVar9;
  if (iVar9 != 0) {
    piVar5 = (int *)(iVar9 + 4);
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar5);
      bVar1 = (bool)hasExclusiveAccess(piVar5);
    } while (!bVar1);
    *piVar5 = *piVar5 + 1;
    DataMemoryBarrier(0x1b);
    uVar4 = *param_4;
  }
  puVar3[2] = uVar4;
  iVar9 = FUN_00117178(puVar3[1],*(undefined4 *)(puVar3[1] + -0xc),0xc70f6907);
  iVar11 = *param_2;
  iVar12 = param_2[1];
  iVar6 = __umodsi3(iVar9,iVar12);
  piVar5 = *(int **)(iVar11 + iVar6 * 4);
  if (piVar5 != (int *)0x0) {
    iVar11 = ((int *)*piVar5)[4];
    __s1 = (void *)*piVar10;
    piVar14 = (int *)*piVar5;
    do {
      if (iVar11 == iVar9) {
        if ((*(size_t *)((int)__s1 + -0xc) == *(size_t *)(piVar14[1] + -0xc)) &&
           (iVar11 = memcmp(__s1,(void *)piVar14[1],*(size_t *)((int)__s1 + -0xc)), iVar11 == 0)) {
          if (piVar5 != (int *)0x0) {
            __s1 = (void *)*piVar5;
          }
          if (piVar5 != (int *)0x0 && __s1 != (void *)0x0) {
            piVar5 = (int *)puVar3[3];
            if (piVar5 != (int *)0x0) {
              piVar14 = piVar5 + 1;
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar14);
                iVar9 = *piVar14;
                bVar1 = (bool)hasExclusiveAccess(piVar14);
              } while (!bVar1);
              *piVar14 = iVar9 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar9 == 1) {
                piVar14 = piVar5 + 2;
                (**(code **)(*piVar5 + 8))(piVar5);
                DataMemoryBarrier(0x1b);
                do {
                  ExclusiveAccess(piVar14);
                  iVar9 = *piVar14;
                  bVar1 = (bool)hasExclusiveAccess(piVar14);
                } while (!bVar1);
                *piVar14 = iVar9 + -1;
                DataMemoryBarrier(0x1b);
                if (iVar9 == 1) {
                  (**(code **)(*piVar5 + 0xc))(piVar5);
                }
              }
            }
            pvVar8 = (void *)(*piVar10 + -0xc);
            if (pvVar8 != *(void **)(DAT_000d44cc + DAT_000d44c8 + 0xd4470)) {
              piVar10 = (int *)(*piVar10 + -4);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar10);
                iVar9 = *piVar10;
                bVar1 = (bool)hasExclusiveAccess(piVar10);
              } while (!bVar1);
              *piVar10 = iVar9 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar9 < 1) {
                operator_delete(pvVar8);
              }
            }
            operator_delete(puVar3);
            uVar2 = 0;
            *param_1 = (int)__s1;
            goto LAB_000d449a;
          }
          break;
        }
      }
      piVar13 = (int *)*piVar14;
      if (piVar13 == (int *)0x0) break;
      iVar11 = piVar13[4];
      iVar7 = __umodsi3(iVar11,iVar12);
      piVar5 = piVar14;
      piVar14 = piVar13;
    } while (iVar7 == iVar6);
  }
  iVar9 = FUN_00061cf0(param_2,iVar6,iVar9,puVar3);
  *param_1 = iVar9;
  uVar2 = 1;
LAB_000d449a:
  *(undefined1 *)(param_1 + 1) = uVar2;
  return;
}



//==== FUN_000d4620 @ 000d4620 size 20

undefined4 FUN_000d4620(undefined4 *param_1,undefined4 *param_2,int param_3)

{
  if (param_3 == 2) {
    *param_1 = *param_2;
  }
  else if (param_3 == 1) {
    *param_1 = param_2;
  }
  return 0;
}



//==== FUN_00110ca4 @ 00110ca4 size 12

void FUN_00110ca4(int param_1)

{
  (*(code *)&LAB_0015d8ec)(param_1 * 1000);
  return;
}



//==== FUN_000d44d0 @ 000d44d0 size 324

void FUN_000d44d0(int *param_1,undefined4 *param_2)

{
  bool bVar1;
  void *pvVar2;
  int iVar3;
  int *piVar4;
  uint uVar5;
  uint uVar6;
  uint uVar7;
  undefined4 uVar8;
  void *pvVar9;
  int iVar10;
  int *piVar11;
  void *pvVar12;
  
  pvVar2 = (void *)*param_1;
  pvVar12 = (void *)param_1[1];
  pvVar9 = (void *)0x0;
  uVar5 = (int)pvVar12 - (int)pvVar2 >> 3;
  uVar6 = uVar5;
  if (uVar5 == 0) {
    uVar6 = 1;
  }
  uVar6 = uVar6 + uVar5;
  uVar7 = uVar6 >> 0x1d;
  if (uVar6 >> 0x1d != 0) {
    uVar7 = 1;
  }
  if (uVar6 < uVar5 || uVar7 != 0) {
    uVar6 = 0x1fffffff;
  }
  if (uVar6 != 0) {
    if (0x1fffffff < uVar6) {
                    /* WARNING: Subroutine does not return */
      FUN_00141674();
    }
    pvVar9 = operator_new(uVar6 << 3);
    pvVar2 = (void *)*param_1;
    pvVar12 = (void *)param_1[1];
  }
  if (((int)pvVar12 - (int)pvVar2 & 0xfffffff8U) + (int)pvVar9 != 0) {
    iVar3 = (int)pvVar12 - (int)pvVar2 >> 3;
    *(undefined4 *)((int)pvVar9 + iVar3 * 8) = *param_2;
    uVar8 = param_2[1];
    param_2[1] = 0;
    *(undefined4 *)((int)pvVar9 + iVar3 * 8 + 4) = uVar8;
    *param_2 = 0;
    pvVar2 = (void *)*param_1;
    pvVar12 = (void *)param_1[1];
  }
  if (pvVar2 == pvVar12) {
    iVar3 = (int)pvVar9 + 8;
  }
  else {
    iVar3 = 0;
    do {
      iVar10 = (int)pvVar9 + iVar3;
      if (iVar10 != 0) {
        *(undefined4 *)((int)pvVar9 + iVar3) = *(undefined4 *)((int)pvVar2 + iVar3);
        *(undefined4 *)(iVar10 + 4) = 0;
        uVar8 = *(undefined4 *)((int)pvVar2 + iVar3 + 4);
        *(undefined4 *)((int)pvVar2 + iVar3 + 4) = 0;
        *(undefined4 *)(iVar10 + 4) = uVar8;
        *(undefined4 *)((int)pvVar2 + iVar3) = 0;
      }
      iVar3 = iVar3 + 8;
    } while ((int)pvVar12 - (int)pvVar2 != iVar3);
    uVar5 = (int)pvVar12 + (-8 - (int)pvVar2);
    pvVar2 = (void *)*param_1;
    pvVar12 = (void *)param_1[1];
    iVar3 = (int)pvVar9 + (uVar5 & 0xfffffff8) + 0x10;
    if (pvVar2 != pvVar12) {
      do {
        piVar11 = *(int **)((int)pvVar2 + 4);
        if (piVar11 != (int *)0x0) {
          piVar4 = piVar11 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar10 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar10 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar10 == 1) {
            piVar4 = piVar11 + 2;
            (**(code **)(*piVar11 + 8))(piVar11);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar10 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar10 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar10 == 1) {
              (**(code **)(*piVar11 + 0xc))(piVar11);
            }
          }
        }
        pvVar2 = (void *)((int)pvVar2 + 8);
      } while (pvVar2 != pvVar12);
      pvVar12 = (void *)*param_1;
    }
  }
  if (pvVar12 != (void *)0x0) {
    operator_delete(pvVar12);
  }
  *param_1 = (int)pvVar9;
  param_1[1] = iVar3;
  param_1[2] = (int)((int)pvVar9 + uVar6 * 8);
  return;
}



//==== FUN_000d4e34 @ 000d4e34 size 170

int FUN_000d4e34(uint *param_1,uint *param_2,int param_3)

{
  uint uVar1;
  int iVar2;
  uint *puVar3;
  undefined1 auStack_28 [16];
  
  iVar2 = 0;
  if ((param_1 < param_2) && (param_1 != (uint *)0x0 && param_3 != 0)) {
    uVar1 = *param_1;
    FUN_000d150c(auStack_28,
                 CONCAT13(*(undefined1 *)(param_3 + ((uVar1 & 0x7fffffff) >> 0x18)),
                          CONCAT12(*(undefined1 *)(param_3 + ((uVar1 & 0x7fffff) >> 0x10)),
                                   CONCAT11(*(undefined1 *)(param_3 + ((uVar1 & 0x7fff) >> 8)),
                                            *(undefined1 *)(param_3 + (uVar1 & 0x7f))))));
    iVar2 = 0;
    uVar1 = FUN_000d4ee0(auStack_28,0,0xffffffff);
    param_1[1] = uVar1 ^ param_1[1];
    uVar1 = FUN_000d4ee0(auStack_28,0,0xffffffff);
    uVar1 = uVar1 ^ param_1[2];
    param_1[2] = uVar1;
    if ((uint *)((int)param_1 + uVar1) <= param_2) {
      if (uVar1 == 0xc) {
        uVar1 = 0xc;
      }
      else {
        iVar2 = uVar1 - 0xc;
        puVar3 = param_1 + 3;
        do {
          uVar1 = FUN_000d4ee0(auStack_28,0,0xffffffff);
          iVar2 = iVar2 + -4;
          *puVar3 = uVar1 ^ *puVar3;
          puVar3 = puVar3 + 1;
        } while (iVar2 != 0);
        uVar1 = param_1[2];
      }
      iVar2 = (int)param_1 + uVar1;
    }
  }
  return iVar2;
}


