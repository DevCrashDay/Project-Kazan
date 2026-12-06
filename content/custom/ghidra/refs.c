STRING 0016170a packfile/%03d/chrmdl%03d
STRING 00161723 packfile/%03d/chrmdl%03d_%02d
STRING 001618bc packfile/000/chrmot000
STRING 001618d3 packfile/001/chrmot001
STRING 001618ea packfile/common
STRING 001618fa packfile/customize_items_connect_data
STRING 00161920 packfile/000/chrcmn000
STRING 00161dcc packfile/%s/chrcmn%s
STRING 00161de1 packfile/%s/chrmot%s
STRING 00161df6 packfile/%s/chrcam%s
STRING 00161e0b packfile/002/chrmot002

//==== FUN_00060450 @ 00060450 [ref]

void FUN_00060450(int param_1,int param_2,int param_3)

{
  bool bVar1;
  int iVar2;
  int iVar3;
  int iVar4;
  undefined4 uVar5;
  int *piVar6;
  undefined1 auStack_70 [4];
  int local_6c [2];
  char acStack_64 [64];
  int local_24;
  
  iVar2 = DAT_00060540;
  local_24 = **(int **)(DAT_00060540 + DAT_0006053c + 0x60464);
  if (param_2 == -1) {
    uVar5 = 0;
  }
  else {
    if (param_3 == 0) {
      iVar3 = DAT_0006054c + 0x6048c;
      iVar4 = DAT_00060550;
    }
    else {
      iVar3 = DAT_00060544 + 0x6047e;
      iVar4 = DAT_00060548;
    }
    snprintf(acStack_64,0x40,(char *)(iVar4 + iVar3),param_2);
    FUN_001443c4(local_6c,acStack_64,auStack_70);
    iVar4 = FUN_00060570(param_1,local_6c,0x10000000,100);
    if ((void *)(local_6c[0] + -0xc) != *(void **)(DAT_00060558 + DAT_00060554 + 0x604ba)) {
      piVar6 = (int *)(local_6c[0] + -4);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar6);
        iVar3 = *piVar6;
        bVar1 = (bool)hasExclusiveAccess(piVar6);
      } while (!bVar1);
      *piVar6 = iVar3 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar3 < 1) {
        operator_delete((void *)(local_6c[0] + -0xc));
      }
    }
    if (iVar4 == 1) {
      if (param_3 == 0) {
        iVar3 = DAT_00060564 + 0x604e4;
        iVar4 = DAT_00060568;
      }
      else {
        iVar3 = DAT_0006055c + 0x604d4;
        iVar4 = DAT_00060560;
      }
      snprintf(acStack_64,0x40,(char *)(iVar4 + iVar3),param_2,param_2);
      uVar5 = FUN_000d1c88(param_1 + 0xc,acStack_64,0,100);
    }
    else {
      uVar5 = 0;
    }
  }
  if (**(int **)(iVar2 + DAT_0006056c + 0x60506) != local_24) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(uVar5);
  }
  return;
}



//==== FUN_000642ec @ 000642ec [ref]

void FUN_000642ec(int param_1)

{
  uint uVar1;
  uint uVar2;
  uint uVar3;
  uint uVar4;
  uint uVar5;
  int iVar6;
  
  FUN_00064380();
  iVar6 = DAT_00064368 + 0x64302;
  uVar1 = FUN_000d1c88(param_1,DAT_0006436c + iVar6,0,100);
  uVar2 = FUN_000d1c88(param_1 + 8,DAT_00064370 + iVar6,0,100);
  uVar3 = FUN_000d1c88(param_1 + 0x68,DAT_00064374 + iVar6,0,100);
  uVar4 = FUN_000d1c88(param_1 + 0x54,DAT_00064378 + iVar6,0,100);
  uVar5 = FUN_000d1c88(param_1 + 0x70,DAT_0006437c + iVar6,0,100);
  if ((uVar5 & uVar4 & uVar1 & uVar2 & uVar3) == 1) {
    *(undefined1 *)(param_1 + 0x79) = 1;
  }
  return;
}



//==== FUN_000a780c @ 000a780c [ref]

/* WARNING: Removing unreachable block (ram,0x000a7a0e) */
/* WARNING: Removing unreachable block (ram,0x000a787e) */
/* WARNING: Removing unreachable block (ram,0x000a7946) */
/* WARNING: Removing unreachable block (ram,0x000a7b6a) */

void FUN_000a780c(int *param_1,int param_2,int param_3,void *param_4)

{
  int iVar1;
  int iVar2;
  char *param3;
  undefined4 *puVar3;
  int *piVar4;
  int iVar5;
  int *piVar6;
  int extraout_r3;
  int *piVar7;
  bool bVar8;
  int local_84;
  int *local_80;
  int local_7c;
  int *local_78;
  int local_74;
  int *local_70;
  undefined1 auStack_6c [4];
  char acStack_68 [64];
  int local_28;
  
  iVar1 = DAT_000a7ebc;
  local_28 = **(int **)(DAT_000a7ebc + DAT_000a7eb8 + 0xa7822);
  iVar2 = param_1[0x10];
  bVar8 = iVar2 == param_2;
  if (bVar8) {
    iVar2 = param_1[0x11];
  }
  if ((bVar8 && iVar2 == param_3) && (iVar2 = memcmp(param_1 + 0x12,param_4,0x44), iVar2 == 0))
  goto LAB_000a7e9a;
  param3 = (char *)FUN_00050a24(param_2);
  if (param_1[0x10] == param_2) {
LAB_000a7dcc:
    if (param_1[0x11] != param_3) goto LAB_000a7dd2;
  }
  else {
    if (*param_1 == 0) {
      puVar3 = operator_new(8);
      *puVar3 = 0;
      puVar3[1] = 0;
      piVar4 = operator_new(0x14);
      iVar5 = DAT_000a7ec4;
      iVar2 = DAT_000a7ec0;
      if (piVar4 != (int *)0x0) {
        piVar4[1] = 1;
        piVar4[2] = 1;
        *piVar4 = iVar2 + iVar5 + 0xa789e;
        piVar4[4] = (int)puVar3;
      }
      *param_1 = (int)puVar3;
      piVar7 = (int *)param_1[1];
      param_1[1] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
    }
    snprintf(acStack_68,0x40,(char *)(DAT_000a7ecc + DAT_000a7ec8 + 0xa790c),param3,param3);
    FUN_000d1c88(*param_1,acStack_68,0,100);
    if (param_1[6] == 0) {
      puVar3 = operator_new(8);
      *puVar3 = 0;
      puVar3[1] = 0;
      piVar4 = operator_new(0x14);
      iVar5 = DAT_000a7ed0;
      iVar2 = DAT_000a7ec4;
      if (piVar4 != (int *)0x0) {
        piVar4[1] = 1;
        piVar4[2] = 1;
        *piVar4 = iVar5 + iVar2 + 0xa7966;
        piVar4[4] = (int)puVar3;
      }
      param_1[6] = (int)puVar3;
      piVar7 = (int *)param_1[7];
      param_1[7] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
    }
    snprintf(acStack_68,0x40,(char *)(DAT_000a7ed8 + DAT_000a7ed4 + 0xa79d4),param3,param3);
    FUN_000d1c88(param_1[6],acStack_68,0,100);
    if (param_1[8] == 0) {
      puVar3 = operator_new(8);
      *puVar3 = 0;
      puVar3[1] = 0;
      piVar4 = operator_new(0x14);
      iVar5 = DAT_000a7edc;
      iVar2 = DAT_000a7ec4;
      if (piVar4 != (int *)0x0) {
        piVar4[1] = 1;
        piVar4[2] = 1;
        *piVar4 = iVar5 + iVar2 + 0xa7a2e;
        piVar4[4] = (int)puVar3;
      }
      param_1[8] = (int)puVar3;
      piVar7 = (int *)param_1[9];
      param_1[9] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
    }
    iVar2 = DAT_000a7ee0 + 0xa7a9c;
    snprintf(acStack_68,0x40,(char *)(DAT_000a7ee4 + iVar2),param3,param3);
    FUN_000d1c88(param_1[8],acStack_68,0,100);
    iVar2 = **(int **)(DAT_000a7ee8 + iVar2);
    if (iVar2 != 0) {
      iVar5 = FUN_0006c19c(iVar2);
      piVar7 = *(int **)(iVar5 + 0x78);
      iVar2 = FUN_0006c19c(iVar2);
      piVar4 = *(int **)(iVar2 + 0x7c);
      iVar2 = (int)piVar4 - (int)piVar7 >> 4;
      if (0 < iVar2) {
        iVar2 = iVar2 + 1;
        iVar5 = extraout_r3;
        do {
          piVar6 = piVar7;
          if (*piVar7 != param_2) {
            piVar6 = piVar7 + 1;
            iVar5 = *piVar6;
          }
          if (*piVar7 == param_2 || iVar5 == param_2) goto LAB_000a7b44;
          piVar6 = piVar7 + 2;
          iVar5 = *piVar6;
          bVar8 = iVar5 == param_2;
          if (!bVar8) {
            piVar6 = piVar7 + 3;
            iVar5 = *piVar6;
          }
          if (bVar8 || iVar5 == param_2) goto LAB_000a7b44;
          iVar2 = iVar2 + -1;
          piVar7 = piVar7 + 4;
        } while (1 < iVar2);
      }
      iVar2 = (int)piVar4 - (int)piVar7 >> 2;
      if (iVar2 == 1) {
LAB_000a7b3c:
        piVar6 = piVar7;
        if (*piVar7 != param_2) {
          piVar6 = piVar4;
        }
      }
      else if (iVar2 == 2) {
LAB_000a7b34:
        piVar6 = piVar7;
        if (*piVar7 != param_2) {
          piVar7 = piVar7 + 1;
          goto LAB_000a7b3c;
        }
      }
      else {
        piVar6 = piVar4;
        if (iVar2 == 3) {
          if (*piVar7 != param_2) {
            piVar7 = piVar7 + 1;
            goto LAB_000a7b34;
          }
          piVar6 = piVar7;
        }
      }
LAB_000a7b44:
      if (piVar4 == piVar6) {
        param_1[10] = 0;
        piVar4 = (int *)param_1[0xb];
        param_1[0xb] = 0;
        if (piVar4 != (int *)0x0) {
          piVar7 = piVar4 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar2 = *piVar7;
            bVar8 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar8);
          *piVar7 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            piVar7 = piVar4 + 2;
            (**(code **)(*piVar4 + 8))(piVar4);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar2 = *piVar7;
              bVar8 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar8);
            *piVar7 = iVar2 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar2 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
      }
      else {
        if (param_1[10] == 0) {
          puVar3 = operator_new(8);
          *puVar3 = 0;
          puVar3[1] = 0;
          piVar4 = operator_new(0x14);
          iVar5 = DAT_000a7eec;
          iVar2 = DAT_000a7ec4;
          if (piVar4 != (int *)0x0) {
            piVar4[1] = 1;
            piVar4[2] = 1;
            *piVar4 = iVar5 + iVar2 + 0xa7b86;
            piVar4[4] = (int)puVar3;
          }
          param_1[10] = (int)puVar3;
          piVar7 = (int *)param_1[0xb];
          param_1[0xb] = (int)piVar4;
          if (piVar7 != (int *)0x0) {
            piVar4 = piVar7 + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar2 = *piVar4;
              bVar8 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar8);
            *piVar4 = iVar2 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar2 == 1) {
              piVar4 = piVar7 + 2;
              (**(code **)(*piVar7 + 8))(piVar7);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar4);
                iVar2 = *piVar4;
                bVar8 = (bool)hasExclusiveAccess(piVar4);
              } while (!bVar8);
              *piVar4 = iVar2 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar2 == 1) {
                (**(code **)(*piVar7 + 0xc))(piVar7);
              }
            }
          }
        }
        FUN_000d1c88(param_1[10],DAT_000a7ef0 + 0xa7be4 + DAT_000a7ef4,0,100);
      }
    }
    if (param_1[4] == 0) {
      FUN_000a8690(&local_74,auStack_6c);
      piVar4 = local_70;
      iVar2 = local_74;
      local_70 = (int *)0x0;
      local_74 = 0;
      param_1[4] = iVar2;
      piVar7 = (int *)param_1[5];
      param_1[5] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
      piVar4 = local_70;
      if (local_70 != (int *)0x0) {
        piVar7 = local_70 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar7);
          iVar2 = *piVar7;
          bVar8 = (bool)hasExclusiveAccess(piVar7);
        } while (!bVar8);
        *piVar7 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar7 = local_70 + 2;
          (**(code **)(*local_70 + 8))(local_70);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar2 = *piVar7;
            bVar8 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar8);
          *piVar7 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar4 + 0xc))(piVar4);
          }
        }
      }
    }
    FUN_000d13f8(param_1[4],param_2);
    if (param_1[0xe] == 0) {
      FUN_000a85d0(&local_7c,auStack_6c);
      piVar4 = local_78;
      iVar2 = local_7c;
      local_78 = (int *)0x0;
      local_7c = 0;
      param_1[0xe] = iVar2;
      piVar7 = (int *)param_1[0xf];
      param_1[0xf] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
      piVar4 = local_78;
      if (local_78 != (int *)0x0) {
        piVar7 = local_78 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar7);
          iVar2 = *piVar7;
          bVar8 = (bool)hasExclusiveAccess(piVar7);
        } while (!bVar8);
        *piVar7 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar7 = local_78 + 2;
          (**(code **)(*local_78 + 8))(local_78);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar2 = *piVar7;
            bVar8 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar8);
          *piVar7 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar4 + 0xc))(piVar4);
          }
        }
      }
    }
    FUN_00082154(param_1[0xe],param_2,param_3,param_4);
    if (param_1[0x10] == param_2) goto LAB_000a7dcc;
LAB_000a7dd2:
    if (param_1[2] == 0) {
      FUN_000a8510(&local_84,acStack_68);
      piVar4 = local_80;
      iVar2 = local_84;
      local_80 = (int *)0x0;
      local_84 = 0;
      param_1[2] = iVar2;
      piVar7 = (int *)param_1[3];
      param_1[3] = (int)piVar4;
      if (piVar7 != (int *)0x0) {
        piVar4 = piVar7 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar4);
          iVar2 = *piVar4;
          bVar8 = (bool)hasExclusiveAccess(piVar4);
        } while (!bVar8);
        *piVar4 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar4 = piVar7 + 2;
          (**(code **)(*piVar7 + 8))(piVar7);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar2 = *piVar4;
            bVar8 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar8);
          *piVar4 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar7 + 0xc))(piVar7);
          }
        }
      }
      piVar4 = local_80;
      if (local_80 != (int *)0x0) {
        piVar7 = local_80 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar7);
          iVar2 = *piVar7;
          bVar8 = (bool)hasExclusiveAccess(piVar7);
        } while (!bVar8);
        *piVar7 = iVar2 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar2 == 1) {
          piVar7 = local_80 + 2;
          (**(code **)(*local_80 + 8))(local_80);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar2 = *piVar7;
            bVar8 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar8);
          *piVar7 = iVar2 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar2 == 1) {
            (**(code **)(*piVar4 + 0xc))(piVar4);
          }
        }
      }
    }
    FUN_00060450(param_1[2],param_2,param_3);
  }
  param_1[0x10] = param_2;
  param_1[0x11] = param_3;
LAB_000a7e9a:
  iVar2 = **(int **)(iVar1 + DAT_000a7ef8 + 0xa7ea2) - local_28;
  if (iVar2 != 0) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(iVar2);
  }
  return;
}



//==== snprintf @ 00028000 [callee]

/* WARNING: Unknown calling convention -- yet parameter storage is locked */

int snprintf(char *__s,size_t __maxlen,char *__format,...)

{
  int iVar1;
  
  iVar1 = (*(code *)PTR_snprintf_001747f4)(__s);
  return iVar1;
}



//==== FUN_001443c4 @ 001443c4 [callee]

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



//==== FUN_00060570 @ 00060570 [callee]

undefined4 FUN_00060570(int param_1,undefined4 param_2,undefined4 param_3,undefined4 param_4)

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
  
  iVar5 = **(int **)(DAT_000606c0 + DAT_000606bc + 0x60582);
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
    FUN_000615d0(&local_30,iVar5,param_3,param_2,param_4);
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



//==== __stack_chk_fail @ 00027f1c [callee]

void __stack_chk_fail(void)

{
  (*(code *)PTR___stack_chk_fail_001747a8)();
  return;
}



//==== FUN_000d1c88 @ 000d1c88 [callee]

undefined4 FUN_000d1c88(undefined4 *param_1,int param_2,undefined4 param_3,undefined4 param_4)

{
  bool bVar1;
  undefined4 uVar2;
  int *piVar3;
  int iVar4;
  int *piVar5;
  
  uVar2 = 0;
  if (param_2 != 0) {
    *param_1 = 0;
    piVar5 = (int *)param_1[1];
    param_1[1] = 0;
    if (piVar5 != (int *)0x0) {
      piVar3 = piVar5 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar3);
        iVar4 = *piVar3;
        bVar1 = (bool)hasExclusiveAccess(piVar3);
      } while (!bVar1);
      *piVar3 = iVar4 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar4 == 1) {
        piVar3 = piVar5 + 2;
        (**(code **)(*piVar5 + 8))(piVar5);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar3);
          iVar4 = *piVar3;
          bVar1 = (bool)hasExclusiveAccess(piVar3);
        } while (!bVar1);
        *piVar3 = iVar4 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar4 == 1) {
          (**(code **)(*piVar5 + 0xc))(piVar5);
        }
      }
    }
    iVar4 = **(int **)(DAT_000d1d34 + DAT_000d1d30 + 0xd1cf4);
    if (((iVar4 == 0) || (iVar4 = FUN_000d3338(iVar4,param_1,param_2,1,param_4), iVar4 != 1)) ||
       (iVar4 = FUN_000d1d38(param_1), iVar4 == 4)) {
      return 0;
    }
    iVar4 = FUN_000d1d38(param_1);
    uVar2 = 0;
    if (iVar4 != 0) {
      uVar2 = 1;
    }
  }
  return uVar2;
}



//==== operator.delete @ 00143040 [callee]

void operator_delete(void *param_1)

{
  operator_delete(param_1);
  return;
}



//==== FUN_00064380 @ 00064380 [callee]

void FUN_00064380(int param_1)

{
  FUN_000d1a10();
  FUN_000d1a10(param_1 + 8);
  FUN_000651cc(param_1 + 0x10);
  FUN_0003d410(param_1 + 0x1c);
  FUN_00033ed8(param_1 + 0x28);
  FUN_000652b0(param_1 + 0x34);
  FUN_00065394(param_1 + 0x48);
  FUN_000d1a10(param_1 + 0x54);
  FUN_0005d9e4(param_1 + 0x5c);
  FUN_000d1a10(param_1 + 0x68);
  FUN_000d1a10(param_1 + 0x70);
  *(undefined1 *)(param_1 + 0x78) = 0;
  return;
}



//==== memcmp @ 00027ef8 [callee]

/* WARNING: Unknown calling convention -- yet parameter storage is locked */

int memcmp(void *__s1,void *__s2,size_t __n)

{
  int iVar1;
  
  iVar1 = (*(code *)PTR_memcmp_0017479c)(__s1);
  return iVar1;
}



//==== operator.new @ 00027eb0 [callee]

void * operator_new(uint param_1)

{
  void *pvVar1;
  
  pvVar1 = (void *)(*(code *)PTR_operator_new_00174784)(param_1);
  return pvVar1;
}



//==== FUN_000a8510 @ 000a8510 [callee]

int * FUN_000a8510(int *param_1)

{
  bool bVar1;
  int iVar2;
  int iVar3;
  void *pvVar4;
  int *piVar5;
  int iVar6;
  int *piVar7;
  
  param_1[0] = 0;
  param_1[1] = 0;
  pvVar4 = operator_new(0xb0);
  *param_1 = (int)pvVar4;
  iVar6 = 0;
  if (pvVar4 != (void *)0x0) {
    FUN_00060014(pvVar4);
    iVar6 = *param_1;
  }
  piVar5 = operator_new(0x14);
  iVar3 = DAT_000a85a8;
  iVar2 = DAT_000a85a4;
  if (piVar5 != (int *)0x0) {
    piVar5[1] = 1;
    piVar5[2] = 1;
    *piVar5 = iVar2 + iVar3 + 0xa854c;
    piVar5[4] = iVar6;
  }
  piVar7 = (int *)param_1[1];
  param_1[1] = (int)piVar5;
  if (piVar7 != (int *)0x0) {
    piVar5 = piVar7 + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar5);
      iVar6 = *piVar5;
      bVar1 = (bool)hasExclusiveAccess(piVar5);
    } while (!bVar1);
    *piVar5 = iVar6 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar6 == 1) {
      piVar5 = piVar7 + 2;
      (**(code **)(*piVar7 + 8))(piVar7);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar5);
        iVar6 = *piVar5;
        bVar1 = (bool)hasExclusiveAccess(piVar5);
      } while (!bVar1);
      *piVar5 = iVar6 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar6 == 1) {
        (**(code **)(*piVar7 + 0xc))(piVar7);
      }
    }
  }
  return param_1;
}



//==== FUN_0006c19c @ 0006c19c [callee]

void FUN_0006c19c(void)

{
  return;
}



//==== FUN_000a8690 @ 000a8690 [callee]

undefined8 * FUN_000a8690(undefined8 *param_1)

{
  bool bVar1;
  int iVar2;
  undefined4 *puVar3;
  int *piVar4;
  int iVar5;
  int *piVar6;
  
  *param_1 = 0;
  puVar3 = operator_new(0x14);
  *(undefined4 **)param_1 = puVar3;
  iVar2 = DAT_000a8738;
  iVar5 = DAT_000a8734;
  if (puVar3 != (undefined4 *)0x0) {
    *puVar3 = 0xffffffff;
    puVar3[1] = iVar5 + iVar2 + 0xa86c0;
    puVar3[2] = 0;
    puVar3[3] = 0;
    puVar3[4] = 0xffffffff;
  }
  piVar4 = operator_new(0x14);
  iVar2 = DAT_000a8740;
  iVar5 = DAT_000a873c;
  if (piVar4 != (int *)0x0) {
    piVar4[1] = 1;
    piVar4[2] = 1;
    *piVar4 = iVar5 + iVar2 + 0xa86de;
    piVar4[4] = (int)puVar3;
  }
  piVar6 = *(int **)((int)param_1 + 4);
  *(int **)((int)param_1 + 4) = piVar4;
  if (piVar6 != (int *)0x0) {
    piVar4 = piVar6 + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar4);
      iVar5 = *piVar4;
      bVar1 = (bool)hasExclusiveAccess(piVar4);
    } while (!bVar1);
    *piVar4 = iVar5 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar5 == 1) {
      piVar4 = piVar6 + 2;
      (**(code **)(*piVar6 + 8))(piVar6);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar4);
        iVar5 = *piVar4;
        bVar1 = (bool)hasExclusiveAccess(piVar4);
      } while (!bVar1);
      *piVar4 = iVar5 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar5 == 1) {
        (**(code **)(*piVar6 + 0xc))(piVar6);
      }
    }
  }
  return param_1;
}



//==== FUN_00050a24 @ 00050a24 [callee]

void FUN_00050a24(int param_1)

{
  int iVar1;
  int iVar2;
  int iVar3;
  int iVar4;
  int iVar5;
  int local_38 [2];
  int local_30;
  char acStack_2c [16];
  int local_1c;
  
  iVar2 = DAT_00050ab4;
  iVar1 = DAT_00050ab0;
  iVar3 = DAT_00050aac + 0x50a34 + DAT_00050ab4;
  local_1c = **(int **)(DAT_00050ab0 + DAT_00050aac + 0x50a34);
  iVar5 = iVar3 + 4;
  iVar3 = *(int *)(iVar3 + 8);
  if (iVar3 == 0) {
LAB_00050a5e:
    iVar4 = iVar5;
  }
  else {
    do {
      iVar4 = iVar3;
      while (*(int *)(iVar4 + 0x10) < param_1) {
        iVar4 = *(int *)(iVar4 + 0xc);
        if (iVar4 == 0) goto LAB_00050a5e;
      }
      iVar5 = iVar4;
      iVar3 = *(int *)(iVar4 + 8);
    } while (*(int *)(iVar4 + 8) != 0);
  }
  local_30 = param_1;
  if ((iVar4 == DAT_00050ab8 + DAT_00050ab4 + 0x50a6a) || (param_1 < *(int *)(iVar4 + 0x10))) {
    iVar5 = DAT_00050abc + 0x50a7e;
    snprintf(acStack_2c,0x10,(char *)(DAT_00050ac0 + iVar5));
    FUN_00050ac8(local_38,iVar2 + iVar5,&local_30,acStack_2c);
    iVar4 = local_38[0];
  }
  if (**(int **)(iVar1 + DAT_00050ac4 + 0x50a9a) != local_1c) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(*(undefined4 *)(iVar4 + 0x14));
  }
  return;
}



//==== FUN_000a85d0 @ 000a85d0 [callee]

int * FUN_000a85d0(int *param_1)

{
  bool bVar1;
  int iVar2;
  int iVar3;
  void *pvVar4;
  int *piVar5;
  int iVar6;
  int *piVar7;
  
  param_1[0] = 0;
  param_1[1] = 0;
  pvVar4 = operator_new(0x6c);
  *param_1 = (int)pvVar4;
  iVar6 = 0;
  if (pvVar4 != (void *)0x0) {
    FUN_00081f7c(pvVar4);
    iVar6 = *param_1;
  }
  piVar5 = operator_new(0x14);
  iVar3 = DAT_000a8668;
  iVar2 = DAT_000a8664;
  if (piVar5 != (int *)0x0) {
    piVar5[1] = 1;
    piVar5[2] = 1;
    *piVar5 = iVar2 + iVar3 + 0xa860c;
    piVar5[4] = iVar6;
  }
  piVar7 = (int *)param_1[1];
  param_1[1] = (int)piVar5;
  if (piVar7 != (int *)0x0) {
    piVar5 = piVar7 + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar5);
      iVar6 = *piVar5;
      bVar1 = (bool)hasExclusiveAccess(piVar5);
    } while (!bVar1);
    *piVar5 = iVar6 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar6 == 1) {
      piVar5 = piVar7 + 2;
      (**(code **)(*piVar7 + 8))(piVar7);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar5);
        iVar6 = *piVar5;
        bVar1 = (bool)hasExclusiveAccess(piVar5);
      } while (!bVar1);
      *piVar5 = iVar6 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar6 == 1) {
        (**(code **)(*piVar7 + 0xc))(piVar7);
      }
    }
  }
  return param_1;
}



//==== FUN_000d13f8 @ 000d13f8 [callee]

void FUN_000d13f8(int *param_1,int param_2)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int iVar4;
  int iVar5;
  undefined1 auStack_68 [4];
  int local_64 [2];
  char acStack_5c [64];
  int local_1c;
  
  iVar2 = DAT_000d14bc;
  local_1c = **(int **)(DAT_000d14bc + DAT_000d14b8 + 0xd140a);
  if (*param_1 != param_2) {
    FUN_00048078(param_1 + 1);
    *param_1 = -1;
    iVar4 = DAT_000d14c4;
    if (param_2 != -1) {
      iVar5 = DAT_000d14c0 + 0xd143a;
      *param_1 = param_2;
      snprintf(acStack_5c,0x40,(char *)(iVar4 + iVar5),param_2);
      FUN_001443c4(local_64,acStack_5c,auStack_68);
      FUN_00060570(param_1 + 1,local_64,0x23564f49,100);
      if ((void *)(local_64[0] + -0xc) != *(void **)(DAT_000d14c8 + iVar5)) {
        piVar3 = (int *)(local_64[0] + -4);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar3);
          iVar4 = *piVar3;
          bVar1 = (bool)hasExclusiveAccess(piVar3);
        } while (!bVar1);
        *piVar3 = iVar4 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar4 < 1) {
          operator_delete((void *)(local_64[0] + -0xc));
        }
      }
    }
  }
  iVar2 = **(int **)(iVar2 + DAT_000d14cc + 0xd14a4) - local_1c;
  if (iVar2 != 0) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(iVar2);
  }
  return;
}



//==== FUN_00082154 @ 00082154 [callee]

void FUN_00082154(int param_1,int param_2,int param_3,int *param_4)

{
  int iVar1;
  int *piVar2;
  int *piVar3;
  void *pvVar4;
  int iVar5;
  char *param2;
  int *piVar6;
  int iVar7;
  int *piVar8;
  int iVar9;
  void *pvVar10;
  char *pcVar11;
  bool bVar12;
  undefined1 auStack_e8 [4];
  int local_e4;
  int local_e0;
  int local_dc;
  int *local_d8;
  char *local_d4;
  undefined1 auStack_d0 [4];
  int local_cc;
  undefined1 auStack_c8 [4];
  int local_c4;
  int *local_c0;
  int local_bc;
  int local_b8;
  int *local_b4;
  undefined1 auStack_b0 [4];
  int local_ac;
  int *local_a8;
  int local_a4;
  int local_a0;
  int *local_9c;
  undefined1 auStack_98 [4];
  int local_94;
  int *local_90;
  int local_8c;
  int local_88;
  int *local_84;
  undefined8 local_80;
  int *local_78;
  int local_74;
  int local_70;
  int *local_6c;
  char acStack_68 [64];
  int local_28;
  
  iVar5 = DAT_00082ad4;
  local_28 = **(int **)(DAT_00082ad4 + DAT_00082ad0 + 0x8216e);
  if (param_2 == -1) goto LAB_00082ab4;
  local_80 = 0;
  local_78 = (int *)0x0;
  if (param_3 == 0) {
    iVar1 = DAT_00082ae0 + 0x821a6;
    iVar7 = DAT_00082ae4;
  }
  else {
    iVar1 = DAT_00082ad8 + 0x82198;
    iVar7 = DAT_00082adc;
  }
  snprintf(acStack_68,0x40,(char *)(iVar7 + iVar1),param_2);
  iVar7 = **(int **)(DAT_00082aec + DAT_00082ae8 + 0x821bc);
  if (iVar7 != 0) {
    iVar1 = FUN_000643e0(iVar7);
    if (iVar1 == 0) {
      *(undefined1 *)(param_1 + 0x1d) = 1;
      *(int *)(param_1 + 0x20) = param_2;
      *(int *)(param_1 + 0x24) = param_3;
      __aeabi_memcpy(param_1 + 0x28,param_4,0x44);
      goto LAB_00082ab4;
    }
    iVar7 = iVar7 + 0x54;
    FUN_000d1fb4(auStack_98,iVar7,0x43494400,acStack_68);
    iVar1 = DAT_00082af4;
    local_70 = local_94;
    local_6c = local_90;
    if (local_90 == (int *)0x0) {
      local_90 = (int *)0x0;
    }
    else {
      piVar8 = local_90 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar8);
        bVar12 = (bool)hasExclusiveAccess(piVar8);
      } while (!bVar12);
      *piVar8 = *piVar8 + 1;
      DataMemoryBarrier(0x1b);
    }
    if (local_90 != (int *)0x0) {
      piVar8 = local_90 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar8);
        bVar12 = (bool)hasExclusiveAccess(piVar8);
      } while (!bVar12);
      *piVar8 = *piVar8 + 1;
      DataMemoryBarrier(0x1b);
    }
    iVar9 = DAT_00082b00;
    local_88 = local_94;
    local_8c = DAT_00082b00 + DAT_00082afc + 0x82274 + 8;
    local_74 = iVar1 + DAT_00082afc + 0x82274 + 8;
    local_84 = local_90;
    FUN_0008343c(&local_74);
    piVar8 = local_6c;
    if (local_6c != (int *)0x0) {
      piVar2 = local_6c + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar2);
        iVar1 = *piVar2;
        bVar12 = (bool)hasExclusiveAccess(piVar2);
      } while (!bVar12);
      *piVar2 = iVar1 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar1 == 1) {
        piVar2 = local_6c + 2;
        (**(code **)(*local_6c + 8))(local_6c);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar1 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar1 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar1 == 1) {
          (**(code **)(*piVar8 + 0xc))(piVar8);
        }
      }
    }
    FUN_0002b4ac(auStack_98);
    bVar12 = false;
    if ((local_88 != 0) && (*(int *)(local_88 + 8) == 3)) {
      bVar12 = true;
    }
    if ((param_3 != 0) && (!bVar12)) {
      snprintf(acStack_68,0x40,(char *)(DAT_00082ae4 + DAT_00082b04 + 0x8230a),param_2);
      FUN_000d1fb4(auStack_b0,iVar7,0x43494400,acStack_68);
      iVar1 = DAT_00082af4;
      local_70 = local_ac;
      local_6c = local_a8;
      if (local_a8 == (int *)0x0) {
        local_a8 = (int *)0x0;
      }
      else {
        piVar8 = local_a8 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = *piVar8 + 1;
        DataMemoryBarrier(0x1b);
      }
      if (local_a8 != (int *)0x0) {
        piVar8 = local_a8 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = *piVar8 + 1;
        DataMemoryBarrier(0x1b);
      }
      local_a0 = local_ac;
      local_a4 = iVar9 + DAT_00082b0c + 0x82394 + 8;
      local_74 = iVar1 + DAT_00082b0c + 0x82394 + 8;
      local_9c = local_a8;
      FUN_0008343c(&local_74);
      piVar8 = local_6c;
      if (local_6c != (int *)0x0) {
        piVar2 = local_6c + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar1 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar1 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar1 == 1) {
          piVar2 = local_6c + 2;
          (**(code **)(*local_6c + 8))(local_6c);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar2);
            iVar1 = *piVar2;
            bVar12 = (bool)hasExclusiveAccess(piVar2);
          } while (!bVar12);
          *piVar2 = iVar1 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar1 == 1) {
            (**(code **)(*piVar8 + 0xc))(piVar8);
          }
        }
      }
      piVar2 = local_84;
      piVar8 = local_9c;
      local_88 = local_a0;
      local_9c = (int *)0x0;
      bVar12 = local_84 != (int *)0x0;
      local_a0 = 0;
      local_84 = piVar8;
      if (bVar12) {
        piVar8 = piVar2 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          iVar1 = *piVar8;
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = iVar1 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar1 == 1) {
          piVar8 = piVar2 + 2;
          (**(code **)(*piVar2 + 8))(piVar2);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar8);
            iVar1 = *piVar8;
            bVar12 = (bool)hasExclusiveAccess(piVar8);
          } while (!bVar12);
          *piVar8 = iVar1 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar1 == 1) {
            (**(code **)(*piVar2 + 0xc))(piVar2);
          }
        }
      }
      local_a4 = DAT_00082b10 + DAT_00082af4 + 0x82466;
      FUN_0008343c(&local_a4);
      piVar8 = local_9c;
      if (local_9c != (int *)0x0) {
        piVar2 = local_9c + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar1 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar1 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar1 == 1) {
          piVar2 = local_9c + 2;
          (**(code **)(*local_9c + 8))(local_9c);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar2);
            iVar1 = *piVar2;
            bVar12 = (bool)hasExclusiveAccess(piVar2);
          } while (!bVar12);
          *piVar2 = iVar1 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar1 == 1) {
            (**(code **)(*piVar8 + 0xc))(piVar8);
          }
        }
      }
      FUN_0002b4ac(auStack_b0);
    }
    if ((local_88 == 0) || (*(int *)(local_88 + 8) != 3)) {
      FUN_000d1fb4(auStack_c8,iVar7,0x43494400,DAT_00082b18 + DAT_00082b14 + 0x824dc);
      iVar7 = DAT_00082af4;
      local_70 = local_c4;
      local_6c = local_c0;
      if (local_c0 == (int *)0x0) {
        local_c0 = (int *)0x0;
      }
      else {
        piVar8 = local_c0 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = *piVar8 + 1;
        DataMemoryBarrier(0x1b);
      }
      if (local_c0 != (int *)0x0) {
        piVar8 = local_c0 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = *piVar8 + 1;
        DataMemoryBarrier(0x1b);
      }
      local_b8 = local_c4;
      local_bc = iVar9 + DAT_00082b20 + 0x82554 + 8;
      local_74 = iVar7 + DAT_00082b20 + 0x82554 + 8;
      local_b4 = local_c0;
      FUN_0008343c(&local_74);
      piVar8 = local_6c;
      if (local_6c != (int *)0x0) {
        piVar2 = local_6c + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar7 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar7 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar7 == 1) {
          piVar2 = local_6c + 2;
          (**(code **)(*local_6c + 8))(local_6c);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar2);
            iVar7 = *piVar2;
            bVar12 = (bool)hasExclusiveAccess(piVar2);
          } while (!bVar12);
          *piVar2 = iVar7 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar7 == 1) {
            (**(code **)(*piVar8 + 0xc))(piVar8);
          }
        }
      }
      piVar2 = local_84;
      piVar8 = local_b4;
      local_88 = local_b8;
      local_b4 = (int *)0x0;
      bVar12 = local_84 != (int *)0x0;
      local_b8 = 0;
      local_84 = piVar8;
      if (bVar12) {
        piVar8 = piVar2 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar8);
          iVar7 = *piVar8;
          bVar12 = (bool)hasExclusiveAccess(piVar8);
        } while (!bVar12);
        *piVar8 = iVar7 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar7 == 1) {
          piVar8 = piVar2 + 2;
          (**(code **)(*piVar2 + 8))(piVar2);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar8);
            iVar7 = *piVar8;
            bVar12 = (bool)hasExclusiveAccess(piVar8);
          } while (!bVar12);
          *piVar8 = iVar7 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar7 == 1) {
            (**(code **)(*piVar2 + 0xc))(piVar2);
          }
        }
      }
      local_bc = DAT_00082b24 + DAT_00082af4 + 0x82626;
      FUN_0008343c(&local_bc);
      piVar8 = local_b4;
      if (local_b4 != (int *)0x0) {
        piVar2 = local_b4 + 1;
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar7 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar7 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar7 == 1) {
          piVar2 = local_b4 + 2;
          (**(code **)(*local_b4 + 8))(local_b4);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar2);
            iVar7 = *piVar2;
            bVar12 = (bool)hasExclusiveAccess(piVar2);
          } while (!bVar12);
          *piVar2 = iVar7 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar7 == 1) {
            (**(code **)(*piVar8 + 0xc))(piVar8);
          }
        }
      }
      FUN_0002b4ac(auStack_c8);
      if (local_88 != 0) goto LAB_00082684;
    }
    else {
LAB_00082684:
      iVar7 = local_88;
      if (*(int *)(local_88 + 8) == 3) {
        pvVar10 = *(void **)(DAT_00082b28 + DAT_00082b2c + 0x8269e);
        piVar8 = param_4;
        do {
          iVar5 = *piVar8;
          if (iVar5 != 0) {
            piVar6 = *(int **)(iVar7 + 0x18);
            piVar2 = *(int **)(iVar7 + 0x1c);
            iVar1 = ((int)piVar2 - (int)piVar6 >> 3) * -0x11111111 >> 2;
            if (0 < iVar1) {
              iVar1 = iVar1 + 1;
              do {
                piVar3 = piVar6;
                if (*piVar6 == iVar5) goto LAB_00082764;
                piVar3 = piVar6 + 0x1e;
                iVar9 = *piVar3;
                bVar12 = iVar9 == iVar5;
                if (!bVar12) {
                  piVar3 = piVar6 + 0x3c;
                  iVar9 = *piVar3;
                }
                if (bVar12 || iVar9 == iVar5) goto LAB_00082764;
                if (piVar6[0x5a] == iVar5) {
                  piVar3 = piVar6 + 0x5a;
                  goto LAB_00082764;
                }
                iVar1 = iVar1 + -1;
                piVar6 = piVar6 + 0x78;
              } while (1 < iVar1);
            }
            iVar1 = ((int)piVar2 - (int)piVar6 >> 3) * -0x11111111;
            if (iVar1 == 1) {
LAB_0008275c:
              piVar3 = piVar6;
              if (*piVar6 != iVar5) {
                piVar3 = piVar2;
              }
            }
            else if (iVar1 == 2) {
LAB_00082754:
              piVar3 = piVar6;
              if (*piVar6 != iVar5) {
                piVar6 = piVar6 + 0x1e;
                goto LAB_0008275c;
              }
            }
            else {
              if (iVar1 != 3) goto LAB_000827aa;
              if (*piVar6 != iVar5) {
                piVar6 = piVar6 + 0x1e;
                goto LAB_00082754;
              }
              piVar3 = piVar6;
            }
LAB_00082764:
            if (piVar3 != (int *)0x0 && piVar3 != piVar2) {
              FUN_001443c4((string *)&local_cc,piVar3 + 2,auStack_d0);
              if (local_80._4_4_ == local_78) {
                std::vector<std::string,std::allocator<std::string>>::
                _M_emplace_back_aux<std::string>
                          ((vector<std::string,std::allocator<std::string>> *)&local_80,
                           (string *)&local_cc);
              }
              else {
                if (local_80._4_4_ == (int *)0x0) {
                  piVar2 = (int *)0x0;
                }
                else {
                  *local_80._4_4_ = local_cc;
                  local_cc = (int)pvVar10 + 0xc;
                  piVar2 = local_80._4_4_;
                }
                local_80 = CONCAT44(piVar2 + 1,(int *)local_80);
              }
              if ((void *)(local_cc + -0xc) != pvVar10) {
                piVar2 = (int *)(local_cc + -4);
                DataMemoryBarrier(0x1b);
                do {
                  ExclusiveAccess(piVar2);
                  iVar5 = *piVar2;
                  bVar12 = (bool)hasExclusiveAccess(piVar2);
                } while (!bVar12);
                *piVar2 = iVar5 + -1;
                DataMemoryBarrier(0x1b);
                if (iVar5 < 1) {
                  operator_delete((void *)(local_cc + -0xc));
                }
              }
            }
          }
LAB_000827aa:
          piVar2 = local_84;
          iVar5 = DAT_00082ad4;
          piVar8 = piVar8 + 1;
        } while (piVar8 != param_4 + 0x11);
        if (local_80._4_4_ != (int *)local_80) {
          *(int *)(param_1 + 0x10) = local_88;
          piVar8 = *(int **)(param_1 + 0x14);
          if (local_84 != piVar8) {
            if (local_84 != (int *)0x0) {
              piVar8 = local_84 + 1;
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar8);
                bVar12 = (bool)hasExclusiveAccess(piVar8);
              } while (!bVar12);
              *piVar8 = *piVar8 + 1;
              DataMemoryBarrier(0x1b);
              piVar8 = *(int **)(param_1 + 0x14);
            }
            if (piVar8 != (int *)0x0) {
              piVar6 = piVar8 + 1;
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar6);
                iVar7 = *piVar6;
                bVar12 = (bool)hasExclusiveAccess(piVar6);
              } while (!bVar12);
              *piVar6 = iVar7 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar7 == 1) {
                piVar6 = piVar8 + 2;
                (**(code **)(*piVar8 + 8))(piVar8);
                DataMemoryBarrier(0x1b);
                do {
                  ExclusiveAccess(piVar6);
                  iVar7 = *piVar6;
                  bVar12 = (bool)hasExclusiveAccess(piVar6);
                } while (!bVar12);
                *piVar6 = iVar7 + -1;
                DataMemoryBarrier(0x1b);
                if (iVar7 == 1) {
                  (**(code **)(*piVar8 + 0xc))(piVar8);
                }
              }
            }
            *(int **)(param_1 + 0x14) = piVar2;
          }
          *(int *)(param_1 + 0x20) = param_2;
          *(int *)(param_1 + 0x24) = param_3;
          __aeabi_memcpy(param_1 + 0x28,param_4,0x44);
        }
      }
    }
    local_8c = DAT_00082b30 + DAT_00082af4 + 0x82870;
    FUN_0008343c(&local_8c);
    piVar8 = local_84;
    if (local_84 != (int *)0x0) {
      piVar2 = local_84 + 1;
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar2);
        iVar7 = *piVar2;
        bVar12 = (bool)hasExclusiveAccess(piVar2);
      } while (!bVar12);
      *piVar2 = iVar7 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar7 == 1) {
        piVar2 = local_84 + 2;
        (**(code **)(*local_84 + 8))(local_84);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar2);
          iVar7 = *piVar2;
          bVar12 = (bool)hasExclusiveAccess(piVar2);
        } while (!bVar12);
        *piVar2 = iVar7 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar7 == 1) {
          (**(code **)(*piVar8 + 0xc))(piVar8);
        }
      }
    }
  }
  piVar8 = local_80._4_4_;
  if (local_80._4_4_ == (int *)local_80) {
    piVar2 = local_80._4_4_;
  }
  else {
    iVar5 = DAT_00082b40 + 0x828d6;
    pcVar11 = *(char **)(DAT_00082b28 + iVar5);
    param2 = (char *)(DAT_00082b34 + iVar5);
    iVar7 = DAT_00082b38 + iVar5 + 8;
    iVar5 = iVar5 + DAT_00082b3c;
    piVar2 = (int *)local_80;
    do {
      FUN_00143d68(&local_d4,piVar2);
      if (*(int *)(local_d4 + -0xc) != 0) {
        snprintf(acStack_68,0x40,param2,local_d4);
        local_dc = 0;
        local_d8 = (int *)0x0;
        local_e0 = iVar7;
        FUN_001443c4(&local_e4,acStack_68,auStack_e8);
        iVar1 = FUN_00060570(&local_e0,&local_e4,0x10000000,100);
        if ((char *)(local_e4 + -0xc) != pcVar11) {
          piVar6 = (int *)(local_e4 + -4);
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar6);
            iVar9 = *piVar6;
            bVar12 = (bool)hasExclusiveAccess(piVar6);
          } while (!bVar12);
          *piVar6 = iVar9 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar9 < 1) {
            operator_delete((char *)(local_e4 + -0xc));
          }
        }
        piVar6 = local_d8;
        if (iVar1 == 1) {
          piVar3 = *(int **)(param_1 + 4);
          if (piVar3 == *(int **)(param_1 + 8)) {
            FUN_00083184(param_1,&local_e0);
          }
          else {
            if (piVar3 == (int *)0x0) {
              iVar1 = 0;
            }
            else {
              piVar3[1] = local_dc;
              local_d8 = (int *)0x0;
              piVar3[2] = (int)piVar6;
              local_dc = 0;
              *piVar3 = iVar7;
              iVar1 = *(int *)(param_1 + 4);
            }
            *(int *)(param_1 + 4) = iVar1 + 0xc;
          }
        }
        local_e0 = iVar5 + 8;
        FUN_00048078(&local_e0);
        piVar6 = local_d8;
        if (local_d8 != (int *)0x0) {
          piVar3 = local_d8 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar3);
            iVar1 = *piVar3;
            bVar12 = (bool)hasExclusiveAccess(piVar3);
          } while (!bVar12);
          *piVar3 = iVar1 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar1 == 1) {
            piVar3 = local_d8 + 2;
            (**(code **)(*local_d8 + 8))(local_d8);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar3);
              iVar1 = *piVar3;
              bVar12 = (bool)hasExclusiveAccess(piVar3);
            } while (!bVar12);
            *piVar3 = iVar1 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar1 == 1) {
              (**(code **)(*piVar6 + 0xc))(piVar6);
            }
          }
        }
      }
      if (local_d4 + -0xc != pcVar11) {
        piVar6 = (int *)(local_d4 + -4);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar6);
          iVar1 = *piVar6;
          bVar12 = (bool)hasExclusiveAccess(piVar6);
        } while (!bVar12);
        *piVar6 = iVar1 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar1 < 1) {
          operator_delete(local_d4 + -0xc);
        }
      }
      piVar2 = piVar2 + 1;
    } while (piVar2 != piVar8);
    piVar8 = (int *)local_80;
    piVar2 = local_80._4_4_;
    iVar5 = DAT_00082ad4;
  }
  if (piVar8 != piVar2) {
    pvVar10 = *(void **)(DAT_00082b28 + DAT_00082b44 + 0x82a6e);
    do {
      pvVar4 = (void *)(*piVar8 + -0xc);
      if (pvVar4 != pvVar10) {
        piVar6 = (int *)(*piVar8 + -4);
        DataMemoryBarrier(0x1b);
        do {
          ExclusiveAccess(piVar6);
          iVar7 = *piVar6;
          bVar12 = (bool)hasExclusiveAccess(piVar6);
        } while (!bVar12);
        *piVar6 = iVar7 + -1;
        DataMemoryBarrier(0x1b);
        if (iVar7 < 1) {
          operator_delete(pvVar4);
        }
      }
      piVar8 = piVar8 + 1;
    } while (piVar8 != piVar2);
    piVar2 = (int *)local_80;
  }
  if (piVar2 != (int *)0x0) {
    operator_delete(piVar2);
  }
LAB_00082ab4:
  iVar5 = **(int **)(iVar5 + DAT_00082b48 + 0x82abc) - local_28;
  if (iVar5 != 0) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail(iVar5);
  }
  return;
}


