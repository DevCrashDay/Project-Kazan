STRING 001618fa packfile/customize_items_connect_data
STRING 00161b10 item/%s
STRING 00161b18 gamesys_instance_item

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



//==== FUN_00082154 @ 00082154 [ref]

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



//==== FUN_00082d74 @ 00082d74 [ref]

void FUN_00082d74(int *param_1,int param_2)

{
  int iVar1;
  int *piVar2;
  void *pvVar3;
  void *pvVar4;
  int iVar5;
  int iVar6;
  int *piVar7;
  int iVar8;
  int *piVar9;
  int iVar10;
  int iVar11;
  int *piVar12;
  int *piVar13;
  bool bVar14;
  undefined8 uVar15;
  undefined8 uVar16;
  int iVar17;
  int iVar18;
  int iVar19;
  int iVar20;
  int iVar21;
  int iVar22;
  undefined1 auStack_98 [4];
  int iStack_94;
  int iStack_90;
  undefined1 auStack_8c [4];
  int iStack_88;
  undefined8 uStack_82;
  undefined2 uStack_7a;
  undefined8 uStack_78;
  undefined2 uStack_70;
  int local_6c;
  
  local_6c = **(int **)(DAT_00083124 + DAT_00083120 + 0x82d8a);
  piVar12 = (int *)**(undefined4 **)(DAT_00083128 + DAT_00083120 + 0x82d8a);
  if (((piVar12 != (int *)0x0) && (iVar10 = param_1[4], iVar10 != 0)) && (*(int *)(iVar10 + 8) == 3)
     ) {
    iVar1 = DAT_0008312c + 0x82dc8;
    piVar13 = param_1 + 10;
    pvVar4 = *(void **)(DAT_00083130 + iVar1);
    iVar5 = DAT_00083134 + iVar1;
    iVar1 = iVar1 + DAT_00083138;
    do {
      piVar7 = *(int **)(iVar10 + 0x18);
      piVar2 = *(int **)(iVar10 + 0x1c);
      iVar6 = *piVar13;
      iVar8 = ((int)piVar2 - (int)piVar7 >> 3) * -0x11111111 >> 2;
      if (0 < iVar8) {
        iVar8 = iVar8 + 1;
        do {
          piVar9 = piVar7;
          if (*piVar7 == iVar6) goto LAB_00082ee2;
          piVar9 = piVar7 + 0x1e;
          iVar11 = *piVar9;
          bVar14 = iVar11 == iVar6;
          if (!bVar14) {
            piVar9 = piVar7 + 0x3c;
            iVar11 = *piVar9;
          }
          if (bVar14 || iVar11 == iVar6) goto LAB_00082ee2;
          if (piVar7[0x5a] == iVar6) {
            piVar9 = piVar7 + 0x5a;
            goto LAB_00082ee2;
          }
          iVar8 = iVar8 + -1;
          piVar7 = piVar7 + 0x78;
        } while (1 < iVar8);
      }
      iVar8 = ((int)piVar2 - (int)piVar7 >> 3) * -0x11111111;
      if (iVar8 == 1) {
LAB_00082eda:
        piVar9 = piVar7;
        if (*piVar7 != iVar6) {
          piVar9 = piVar2;
        }
LAB_00082ee2:
        if (piVar9 != (int *)0x0 && piVar9 != piVar2) {
          FUN_001443c4(&iStack_88,piVar9 + 2,auStack_8c);
          iVar8 = *piVar9;
          FUN_00143d68(&iStack_90,&iStack_88);
          iVar6 = param_1[1];
          if (*param_1 == iVar6) {
            iVar6 = -1;
          }
          else {
            piVar2 = (int *)(*param_1 + 4);
            do {
              if ((*piVar2 != 0) &&
                 (iVar11 = FUN_00142e4c(&iStack_90,*(undefined4 *)(*piVar2 + 0xc)), iVar11 == 0)) {
                iVar6 = (**(code **)(*(int *)*piVar2 + 0x18))();
                goto LAB_00082f4a;
              }
              piVar2 = piVar2 + 3;
            } while ((int)piVar2 - iVar6 != 4);
            iVar6 = -1;
          }
LAB_00082f4a:
          if ((void *)(iStack_90 + -0xc) != pvVar4) {
            piVar2 = (int *)(iStack_90 + -4);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar2);
              iVar11 = *piVar2;
              bVar14 = (bool)hasExclusiveAccess(piVar2);
            } while (!bVar14);
            *piVar2 = iVar11 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar11 < 1) {
              operator_delete((void *)(iStack_90 + -0xc));
            }
          }
          uStack_70 = *(undefined2 *)((int)piVar9 + 0x4e);
          uStack_78 = *(undefined8 *)((int)piVar9 + 0x46);
          uVar15 = *(undefined8 *)(piVar9 + 0x17);
          uVar16 = *(undefined8 *)(piVar9 + 0x19);
          iVar11 = piVar9[1];
          iVar17 = piVar9[0x1b];
          iVar18 = piVar9[0x1c];
          iVar19 = piVar9[0x1d];
          iVar20 = piVar9[0x14];
          iVar21 = piVar9[0x15];
          iVar22 = piVar9[0x16];
          FUN_001443c4(&iStack_94,iVar5,auStack_98);
          piVar2 = operator_new(0x60);
          *piVar2 = iVar1 + 8;
          piVar2[4] = iVar20;
          piVar2[5] = iVar21;
          piVar2[6] = iVar22;
          piVar2[7] = 0;
          *(undefined8 *)(piVar2 + 8) = uVar15;
          *(undefined8 *)(piVar2 + 10) = uVar16;
          piVar2[0xc] = iVar17;
          piVar2[0xd] = iVar18;
          piVar2[0xe] = iVar19;
          piVar2[0xf] = 0;
          piVar2[0x10] = iVar8;
          piVar2[0x11] = iVar6;
          piVar2[0x12] = iVar11;
          *(undefined2 *)(piVar2 + 0x15) = uStack_70;
          *(undefined8 *)(piVar2 + 0x13) = uStack_78;
          *(undefined8 *)((int)piVar2 + 0x56) = uStack_82;
          *(undefined2 *)((int)piVar2 + 0x5e) = uStack_7a;
          piVar7 = (int *)piVar12[6];
          if (piVar7 == (int *)(piVar12[8] + -0x18)) {
            if ((uint)(piVar12[1] - (piVar12[9] - *piVar12 >> 2)) < 2) {
              FUN_0003d334(piVar12,1,0);
            }
            pvVar3 = operator_new(0x1f8);
            *(void **)(piVar12[9] + 4) = pvVar3;
            piVar7 = (int *)piVar12[6];
            if (piVar7 != (int *)0x0) {
              *piVar7 = iStack_94;
              iStack_94 = (int)pvVar4 + 0xc;
              piVar7[1] = 0;
              piVar7[2] = 2;
              piVar7[3] = 0;
              piVar7[4] = param_2;
              piVar7[5] = (int)piVar2;
              piVar2 = (int *)0x0;
            }
            iVar6 = piVar12[9];
            piVar12[9] = iVar6 + 4;
            iVar6 = *(int *)(iVar6 + 4);
            piVar12[7] = iVar6;
            piVar12[8] = iVar6 + 0x1f8;
          }
          else {
            iVar6 = 0;
            if (piVar7 != (int *)0x0) {
              *piVar7 = iStack_94;
              iStack_94 = (int)pvVar4 + 0xc;
              piVar7[1] = 0;
              piVar7[2] = 2;
              piVar7[3] = 0;
              piVar7[4] = param_2;
              piVar7[5] = (int)piVar2;
              piVar2 = (int *)0x0;
              iVar6 = piVar12[6];
            }
            iVar6 = iVar6 + 0x18;
          }
          piVar12[6] = iVar6;
          if (piVar2 != (int *)0x0) {
            (**(code **)(*piVar2 + 4))(piVar2);
          }
          if ((void *)(iStack_94 + -0xc) != pvVar4) {
            piVar2 = (int *)(iStack_94 + -4);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar2);
              iVar6 = *piVar2;
              bVar14 = (bool)hasExclusiveAccess(piVar2);
            } while (!bVar14);
            *piVar2 = iVar6 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar6 < 1) {
              operator_delete((void *)(iStack_94 + -0xc));
            }
          }
          if ((void *)(iStack_88 + -0xc) != pvVar4) {
            piVar2 = (int *)(iStack_88 + -4);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar2);
              iVar6 = *piVar2;
              bVar14 = (bool)hasExclusiveAccess(piVar2);
            } while (!bVar14);
            *piVar2 = iVar6 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar6 < 1) {
              operator_delete((void *)(iStack_88 + -0xc));
            }
          }
        }
      }
      else {
        if (iVar8 == 2) {
LAB_00082ed2:
          piVar9 = piVar7;
          if (*piVar7 != iVar6) {
            piVar7 = piVar7 + 0x1e;
            goto LAB_00082eda;
          }
          goto LAB_00082ee2;
        }
        if (iVar8 == 3) {
          if (*piVar7 != iVar6) {
            piVar7 = piVar7 + 0x1e;
            goto LAB_00082ed2;
          }
          piVar9 = piVar7;
          goto LAB_00082ee2;
        }
      }
      piVar13 = piVar13 + 1;
      param_1[6] = param_2;
    } while (piVar13 != param_1 + 0x1b);
  }
  if (**(int **)(DAT_00083124 + DAT_0008313c + 0x8310a) != local_6c) {
                    /* WARNING: Subroutine does not return */
    __stack_chk_fail();
  }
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



//==== snprintf @ 00028000 [callee]

/* WARNING: Unknown calling convention -- yet parameter storage is locked */

int snprintf(char *__s,size_t __maxlen,char *__format,...)

{
  int iVar1;
  
  iVar1 = (*(code *)PTR_snprintf_001747f4)(__s);
  return iVar1;
}



//==== FUN_000d1fb4 @ 000d1fb4 [callee]

void FUN_000d1fb4(int *param_1,int *param_2,int param_3,int param_4)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  int iVar5;
  int iVar6;
  int local_30;
  int *local_2c;
  int *local_28 [2];
  code *local_20;
  int local_1c;
  
  iVar2 = DAT_000d2154;
  iVar5 = DAT_000d2148;
  iVar6 = *param_2;
  if (iVar6 == 0) {
    *param_1 = 0;
    param_1[1] = 0;
    *param_1 = iVar2 + iVar5 + 0xd20a0;
    param_1[1] = 0;
    param_1[2] = 0;
    return;
  }
  local_28[0] = operator_new(0xc);
  local_1c = DAT_000d2140;
  iVar5 = DAT_000d213c;
  iVar2 = DAT_000d2138 + 0xd1fdc;
  *local_28[0] = (int)local_28;
  local_28[0][1] = param_3;
  local_1c = local_1c + iVar2;
  local_28[0][2] = param_4;
  local_20 = (code *)(iVar2 + iVar5);
  FUN_000d23e4(&local_30,local_28[0],iVar6);
  piVar4 = local_2c;
  iVar2 = DAT_000d2150;
  iVar5 = DAT_000d2148;
  if (local_30 == 0) {
    *param_1 = 0;
    param_1[1] = 0;
    *param_1 = iVar2 + iVar5 + 0xd20be;
    param_1[1] = 0;
    param_1[2] = 0;
  }
  else if (local_2c == (int *)0x0) {
    *param_1 = DAT_000d214c + DAT_000d2148 + 0xd20d4;
    param_1[1] = local_30;
    param_1[2] = 0;
  }
  else {
    piVar3 = local_2c + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar3);
      bVar1 = (bool)hasExclusiveAccess(piVar3);
    } while (!bVar1);
    *piVar3 = *piVar3 + 1;
    DataMemoryBarrier(0x1b);
    *param_1 = DAT_000d2144 + DAT_000d2148 + 0xd202c;
    param_1[1] = local_30;
    param_1[2] = (int)local_2c;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar3);
      bVar1 = (bool)hasExclusiveAccess(piVar3);
    } while (!bVar1);
    *piVar3 = *piVar3 + 1;
    DataMemoryBarrier(0x1b);
    param_1[1] = local_30;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar3);
      iVar5 = *piVar3;
      bVar1 = (bool)hasExclusiveAccess(piVar3);
    } while (!bVar1);
    *piVar3 = iVar5 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar5 == 1) {
      piVar3 = local_2c + 2;
      (**(code **)(*local_2c + 8))(local_2c);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar3);
        iVar5 = *piVar3;
        bVar1 = (bool)hasExclusiveAccess(piVar3);
      } while (!bVar1);
      *piVar3 = iVar5 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar5 == 1) {
        (**(code **)(*piVar4 + 0xc))(piVar4);
      }
    }
  }
  if (local_2c != (int *)0x0) {
    piVar4 = local_2c + 1;
    DataMemoryBarrier(0x1b);
    do {
      ExclusiveAccess(piVar4);
      iVar5 = *piVar4;
      bVar1 = (bool)hasExclusiveAccess(piVar4);
    } while (!bVar1);
    *piVar4 = iVar5 + -1;
    DataMemoryBarrier(0x1b);
    if (iVar5 == 1) {
      piVar4 = local_2c + 2;
      (**(code **)(*local_2c + 8))(local_2c);
      DataMemoryBarrier(0x1b);
      do {
        ExclusiveAccess(piVar4);
        iVar5 = *piVar4;
        bVar1 = (bool)hasExclusiveAccess(piVar4);
      } while (!bVar1);
      *piVar4 = iVar5 + -1;
      DataMemoryBarrier(0x1b);
      if (iVar5 == 1) {
        (**(code **)(*local_2c + 0xc))(local_2c);
      }
    }
  }
  if (local_20 != (code *)0x0) {
    (*local_20)(local_28,local_28,3);
  }
  return;
}



//==== operator.delete @ 00027ee0 [callee]

void operator_delete(void *param_1)

{
  (*(code *)PTR_operator_delete_00174794)(param_1);
  return;
}



//==== FUN_00083184 @ 00083184 [callee]

void FUN_00083184(int *param_1,int param_2)

{
  int iVar1;
  int *piVar2;
  int iVar3;
  uint uVar4;
  uint uVar5;
  int iVar6;
  undefined4 *puVar7;
  void *pvVar8;
  undefined4 *puVar9;
  undefined4 uVar10;
  int iVar11;
  undefined4 *puVar12;
  
  puVar12 = (undefined4 *)*param_1;
  puVar9 = (undefined4 *)param_1[1];
  pvVar8 = (void *)0x0;
  iVar3 = (int)puVar9 - (int)puVar12 >> 2;
  uVar4 = iVar3 * -0x55555555;
  uVar5 = uVar4;
  if ((int)puVar9 - (int)puVar12 == 0) {
    uVar5 = 1;
  }
  uVar5 = iVar3 * -0x55555555 + uVar5;
  if (uVar5 < uVar4 || 0x15555555 < uVar5) {
    uVar5 = 0x15555555;
  }
  if (uVar5 != 0) {
    if (0x15555555 < uVar5) {
                    /* WARNING: Subroutine does not return */
      FUN_00141674();
    }
    pvVar8 = operator_new(uVar5 * 0xc);
    puVar12 = (undefined4 *)*param_1;
    puVar9 = (undefined4 *)param_1[1];
  }
  iVar11 = DAT_000832f0;
  iVar3 = DAT_000832ec;
  piVar2 = (int *)(((int)puVar9 - (int)puVar12 & 0xfffffffcU) + (int)pvVar8);
  if (piVar2 != (int *)0x0) {
    iVar1 = (int)puVar9 - (int)puVar12 >> 2;
    *(undefined4 *)((int)pvVar8 + iVar1 * 4 + 4) = *(undefined4 *)(param_2 + 4);
    uVar10 = *(undefined4 *)(param_2 + 8);
    *(undefined4 *)(param_2 + 8) = 0;
    *(undefined4 *)((int)pvVar8 + iVar1 * 4 + 8) = uVar10;
    *(undefined4 *)(param_2 + 4) = 0;
    *piVar2 = iVar11 + iVar3 + 0x8322a;
    puVar12 = (undefined4 *)*param_1;
    puVar9 = (undefined4 *)param_1[1];
  }
  if (puVar12 == puVar9) {
    iVar3 = (int)pvVar8 + 0xc;
  }
  else {
    iVar11 = DAT_000832f8 + DAT_000832f4 + 0x8325c;
    iVar3 = DAT_000832f4 + 0x8325c + DAT_000832f0;
    iVar1 = 0;
    do {
      iVar6 = (int)pvVar8 + iVar1;
      if (iVar6 != 0) {
        *(int *)((int)pvVar8 + iVar1) = iVar11 + 8;
        *(undefined4 *)(iVar6 + 4) = *(undefined4 *)((int)puVar12 + iVar1 + 4);
        *(undefined4 *)(iVar6 + 8) = 0;
        uVar10 = *(undefined4 *)((int)puVar12 + iVar1 + 8);
        *(undefined4 *)((int)puVar12 + iVar1 + 8) = 0;
        *(undefined4 *)(iVar6 + 8) = uVar10;
        *(undefined4 *)((int)puVar12 + iVar1 + 4) = 0;
        *(int *)((int)pvVar8 + iVar1) = iVar3 + 8;
      }
      iVar1 = iVar1 + 0xc;
    } while ((int)puVar9 - (int)puVar12 != iVar1);
    uVar4 = (int)puVar9 + (-0xc - (int)puVar12);
    puVar9 = (undefined4 *)param_1[1];
    iVar3 = (int)pvVar8 + (uVar4 / 0xc) * 0xc + 0x18;
    puVar12 = (undefined4 *)*param_1;
    if ((undefined4 *)*param_1 != puVar9) {
      do {
        puVar7 = puVar12 + 3;
        (**(code **)*puVar12)();
        puVar12 = puVar7;
      } while (puVar9 != puVar7);
      puVar9 = (undefined4 *)*param_1;
    }
  }
  if (puVar9 != (undefined4 *)0x0) {
    operator_delete(puVar9);
  }
  *param_1 = (int)pvVar8;
  param_1[1] = iVar3;
  param_1[2] = (int)((int)pvVar8 + uVar5 * 0xc);
  return;
}



//==== _M_emplace_back_aux<std::string> @ 000282a0 [callee]

void __thiscall
std::vector<std::string,std::allocator<std::string>>::_M_emplace_back_aux<std::string>
          (vector<std::string,std::allocator<std::string>> *this,string *param_1)

{
  (*(code *)PTR__M_emplace_back_aux<std::string>_001748d4)(this);
  return;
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



//==== FUN_000643e0 @ 000643e0 [callee]

undefined4 FUN_000643e0(int param_1)

{
  bool bVar1;
  undefined4 uVar2;
  int iVar3;
  int *piVar4;
  int iVar5;
  int iVar6;
  int *piVar7;
  int iVar8;
  int iVar9;
  undefined1 auStack_dc [4];
  undefined4 local_d8;
  int *local_d4;
  int local_d0;
  undefined4 local_cc;
  int *local_c8;
  undefined1 auStack_c4 [4];
  undefined4 local_c0;
  int *local_bc;
  int local_b8;
  undefined4 local_b4;
  int *local_b0;
  undefined4 local_ac;
  int *local_a8;
  undefined1 auStack_a4 [4];
  undefined4 local_a0;
  int *local_9c;
  int local_98;
  undefined4 local_94;
  int *local_90;
  undefined1 auStack_8c [4];
  undefined4 local_88;
  int *local_84;
  int local_80;
  undefined4 local_7c;
  int *local_78;
  undefined1 auStack_74 [4];
  undefined4 local_70;
  int *local_6c;
  int local_68;
  undefined4 local_64;
  int *local_60;
  undefined1 auStack_5c [4];
  undefined4 local_58;
  int *local_54;
  int local_50;
  undefined4 local_4c;
  int *local_48;
  undefined1 auStack_44 [4];
  undefined4 local_40;
  int *local_3c;
  int local_38;
  undefined4 local_34;
  int *local_30;
  int local_2c;
  undefined4 local_28;
  int *local_24;
  
  if (*(char *)(param_1 + 0x78) != '\0') {
    return 1;
  }
  iVar3 = FUN_000d1d38(param_1);
  if ((iVar3 == 3) && (iVar3 = FUN_000d1d38(param_1 + 8), iVar3 == 3)) {
    iVar9 = param_1 + 0x68;
    iVar3 = FUN_000d1d38(iVar9);
    if ((iVar3 == 3) && (iVar3 = FUN_000d1d38(param_1 + 0x54), iVar3 == 3)) {
      iVar8 = param_1 + 0x70;
      iVar3 = FUN_000d1d38(iVar8);
      if (iVar3 == 3) {
        FUN_000d1fb4(auStack_44,iVar9,0x59524400,DAT_00065094 + DAT_00065090 + 0x6444a);
        iVar3 = DAT_00065098;
        local_28 = local_40;
        local_24 = local_3c;
        if (local_3c == (int *)0x0) {
          local_3c = (int *)0x0;
        }
        else {
          piVar4 = local_3c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_3c != (int *)0x0) {
          piVar4 = local_3c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_34 = local_40;
        local_38 = DAT_000650a4 + DAT_000650a0 + 0x644cc + 8;
        local_2c = iVar3 + DAT_000650a0 + 0x644cc + 8;
        local_30 = local_3c;
        FUN_000651cc(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_30;
        uVar2 = local_34;
        local_30 = (int *)0x0;
        local_34 = 0;
        *(undefined4 *)(param_1 + 0x14) = uVar2;
        piVar7 = *(int **)(param_1 + 0x18);
        *(int **)(param_1 + 0x18) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_38 = DAT_000650a8 + iVar3 + 0x64598;
        FUN_000651cc(&local_38);
        piVar4 = local_30;
        if (local_30 != (int *)0x0) {
          piVar7 = local_30 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_30 + 2;
            (**(code **)(*local_30 + 8))(local_30);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_44);
        FUN_000d1fb4(auStack_5c,iVar9,0x4350524d,DAT_000650b0 + DAT_000650ac + 0x64602);
        iVar3 = DAT_000650b4;
        local_28 = local_58;
        local_24 = local_54;
        if (local_54 == (int *)0x0) {
          local_54 = (int *)0x0;
        }
        else {
          piVar4 = local_54 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_54 != (int *)0x0) {
          piVar4 = local_54 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_4c = local_58;
        local_50 = DAT_000650c0 + DAT_000650bc + 0x6467c + 8;
        local_2c = iVar3 + DAT_000650bc + 0x6467c + 8;
        local_48 = local_54;
        FUN_0003d410(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_48;
        uVar2 = local_4c;
        local_48 = (int *)0x0;
        local_4c = 0;
        *(undefined4 *)(param_1 + 0x20) = uVar2;
        piVar7 = *(int **)(param_1 + 0x24);
        *(int **)(param_1 + 0x24) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_50 = DAT_000650c4 + iVar3 + 0x64748;
        FUN_0003d410(&local_50);
        piVar4 = local_48;
        if (local_48 != (int *)0x0) {
          piVar7 = local_48 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_48 + 2;
            (**(code **)(*local_48 + 8))(local_48);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_5c);
        FUN_000d1fb4(auStack_74,iVar9,0x56424e00,DAT_000650cc + DAT_000650c8 + 0x647b2);
        iVar3 = DAT_000650d0;
        local_28 = local_70;
        local_24 = local_6c;
        if (local_6c == (int *)0x0) {
          local_6c = (int *)0x0;
        }
        else {
          piVar4 = local_6c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_6c != (int *)0x0) {
          piVar4 = local_6c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_64 = local_70;
        local_68 = DAT_000650dc + DAT_000650d8 + 0x6482c + 8;
        local_2c = iVar3 + DAT_000650d8 + 0x6482c + 8;
        local_60 = local_6c;
        FUN_00033ed8(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_60;
        uVar2 = local_64;
        local_60 = (int *)0x0;
        local_64 = 0;
        *(undefined4 *)(param_1 + 0x2c) = uVar2;
        piVar7 = *(int **)(param_1 + 0x30);
        *(int **)(param_1 + 0x30) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_68 = DAT_000650e0 + iVar3 + 0x648f8;
        FUN_00033ed8(&local_68);
        piVar4 = local_60;
        if (local_60 != (int *)0x0) {
          piVar7 = local_60 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_60 + 2;
            (**(code **)(*local_60 + 8))(local_60);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_74);
        FUN_000d1fb4(auStack_8c,iVar9,0x45535100,DAT_000650e8 + DAT_000650e4 + 0x64962);
        iVar3 = DAT_000650ec;
        local_28 = local_88;
        local_24 = local_84;
        if (local_84 == (int *)0x0) {
          local_84 = (int *)0x0;
        }
        else {
          piVar4 = local_84 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_84 != (int *)0x0) {
          piVar4 = local_84 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_7c = local_88;
        local_80 = DAT_000650f8 + DAT_000650f4 + 0x649dc + 8;
        local_2c = iVar3 + DAT_000650f4 + 0x649dc + 8;
        local_78 = local_84;
        FUN_000652b0(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_78;
        uVar2 = local_7c;
        local_78 = (int *)0x0;
        local_7c = 0;
        *(undefined4 *)(param_1 + 0x38) = uVar2;
        piVar7 = *(int **)(param_1 + 0x3c);
        *(int **)(param_1 + 0x3c) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_80 = DAT_000650fc + iVar3 + 0x64aa8;
        FUN_000652b0(&local_80);
        piVar4 = local_78;
        if (local_78 != (int *)0x0) {
          piVar7 = local_78 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_78 + 2;
            (**(code **)(*local_78 + 8))(local_78);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_8c);
        FUN_000d1fb4(auStack_a4,iVar9,0x42465442,DAT_00065104 + DAT_00065100 + 0x64b12);
        iVar3 = DAT_00065108;
        local_28 = local_a0;
        local_24 = local_9c;
        if (local_9c == (int *)0x0) {
          local_9c = (int *)0x0;
        }
        else {
          piVar4 = local_9c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_9c != (int *)0x0) {
          piVar4 = local_9c + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_94 = local_a0;
        local_98 = DAT_00065114 + DAT_00065110 + 0x64b8c + 8;
        local_2c = iVar3 + DAT_00065110 + 0x64b8c + 8;
        local_90 = local_9c;
        FUN_00065394(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_90;
        uVar2 = local_94;
        local_90 = (int *)0x0;
        local_94 = 0;
        *(undefined4 *)(param_1 + 0x4c) = uVar2;
        piVar7 = *(int **)(param_1 + 0x50);
        *(int **)(param_1 + 0x50) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_98 = DAT_00065118 + iVar3 + 0x64c58;
        FUN_00065394(&local_98);
        piVar4 = local_90;
        if (local_90 != (int *)0x0) {
          piVar7 = local_90 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_90 + 2;
            (**(code **)(*local_90 + 8))(local_90);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_a4);
        if (*(int *)(param_1 + 0x40) == 0) {
          FUN_00065658(&local_ac,&local_2c);
          piVar4 = local_a8;
          uVar2 = local_ac;
          local_a8 = (int *)0x0;
          local_ac = 0;
          *(undefined4 *)(param_1 + 0x40) = uVar2;
          piVar7 = *(int **)(param_1 + 0x44);
          *(int **)(param_1 + 0x44) = piVar4;
          if (piVar7 != (int *)0x0) {
            piVar4 = piVar7 + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar3 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              piVar4 = piVar7 + 2;
              (**(code **)(*piVar7 + 8))(piVar7);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar4);
                iVar3 = *piVar4;
                bVar1 = (bool)hasExclusiveAccess(piVar4);
              } while (!bVar1);
              *piVar4 = iVar3 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar3 == 1) {
                (**(code **)(*piVar7 + 0xc))(piVar7);
              }
            }
          }
          piVar4 = local_a8;
          if (local_a8 != (int *)0x0) {
            piVar7 = local_a8 + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              piVar7 = local_a8 + 2;
              (**(code **)(*local_a8 + 8))(local_a8);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar7);
                iVar3 = *piVar7;
                bVar1 = (bool)hasExclusiveAccess(piVar7);
              } while (!bVar1);
              *piVar7 = iVar3 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar3 == 1) {
                (**(code **)(*piVar4 + 0xc))(piVar4);
              }
            }
          }
        }
        iVar3 = **(int **)(DAT_00065120 + DAT_0006511c + 0x64d72);
        if (iVar3 != 0) {
          FUN_000d1fb4(auStack_c4,iVar9,0x47505244,DAT_00065128 + DAT_00065124 + 0x64d8e);
          iVar5 = DAT_0006512c;
          local_28 = local_c0;
          local_24 = local_bc;
          if (local_bc == (int *)0x0) {
            local_bc = (int *)0x0;
          }
          else {
            piVar4 = local_bc + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = *piVar4 + 1;
            DataMemoryBarrier(0x1b);
          }
          if (local_bc != (int *)0x0) {
            piVar4 = local_bc + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = *piVar4 + 1;
            DataMemoryBarrier(0x1b);
          }
          local_b4 = local_c0;
          local_b8 = DAT_00065138 + DAT_00065134 + 0x64e04 + 8;
          local_2c = iVar5 + DAT_00065134 + 0x64e04 + 8;
          local_b0 = local_bc;
          FUN_00065478(&local_2c);
          piVar4 = local_24;
          if (local_24 != (int *)0x0) {
            piVar7 = local_24 + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar6 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar6 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar6 == 1) {
              piVar7 = local_24 + 2;
              (**(code **)(*local_24 + 8))(local_24);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar7);
                iVar6 = *piVar7;
                bVar1 = (bool)hasExclusiveAccess(piVar7);
              } while (!bVar1);
              *piVar7 = iVar6 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar6 == 1) {
                (**(code **)(*piVar4 + 0xc))(piVar4);
              }
            }
          }
          FUN_0006bfe0(iVar3,&local_b8);
          local_b8 = DAT_0006513c + iVar5 + 0x64e7e;
          FUN_00065478(&local_b8);
          piVar4 = local_b0;
          if (local_b0 != (int *)0x0) {
            piVar7 = local_b0 + 1;
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              piVar7 = local_b0 + 2;
              (**(code **)(*local_b0 + 8))(local_b0);
              DataMemoryBarrier(0x1b);
              do {
                ExclusiveAccess(piVar7);
                iVar3 = *piVar7;
                bVar1 = (bool)hasExclusiveAccess(piVar7);
              } while (!bVar1);
              *piVar7 = iVar3 + -1;
              DataMemoryBarrier(0x1b);
              if (iVar3 == 1) {
                (**(code **)(*piVar4 + 0xc))(piVar4);
              }
            }
          }
          FUN_0002b4ac(auStack_c4);
        }
        FUN_000d1fb4(auStack_dc,iVar8,0x4d484400,DAT_00065144 + DAT_00065140 + 0x64ee4);
        iVar3 = DAT_00065148;
        local_28 = local_d8;
        local_24 = local_d4;
        if (local_d4 == (int *)0x0) {
          local_d4 = (int *)0x0;
        }
        else {
          piVar4 = local_d4 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        if (local_d4 != (int *)0x0) {
          piVar4 = local_d4 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = *piVar4 + 1;
          DataMemoryBarrier(0x1b);
        }
        local_cc = local_d8;
        local_d0 = DAT_00065154 + DAT_00065150 + 0x64f56 + 8;
        local_2c = iVar3 + DAT_00065150 + 0x64f56 + 8;
        local_c8 = local_d4;
        FUN_0005d9e4(&local_2c);
        piVar4 = local_24;
        if (local_24 != (int *)0x0) {
          piVar7 = local_24 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar5 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar7 = local_24 + 2;
            (**(code **)(*local_24 + 8))(local_24);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar5 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        piVar4 = local_c8;
        uVar2 = local_cc;
        local_c8 = (int *)0x0;
        local_cc = 0;
        *(undefined4 *)(param_1 + 0x60) = uVar2;
        piVar7 = *(int **)(param_1 + 100);
        *(int **)(param_1 + 100) = piVar4;
        if (piVar7 != (int *)0x0) {
          piVar4 = piVar7 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar4);
            iVar5 = *piVar4;
            bVar1 = (bool)hasExclusiveAccess(piVar4);
          } while (!bVar1);
          *piVar4 = iVar5 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar5 == 1) {
            piVar4 = piVar7 + 2;
            (**(code **)(*piVar7 + 8))(piVar7);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar4);
              iVar5 = *piVar4;
              bVar1 = (bool)hasExclusiveAccess(piVar4);
            } while (!bVar1);
            *piVar4 = iVar5 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar5 == 1) {
              (**(code **)(*piVar7 + 0xc))(piVar7);
            }
          }
        }
        local_d0 = DAT_00065158 + iVar3 + 0x65020;
        FUN_0005d9e4(&local_d0);
        piVar4 = local_c8;
        if (local_c8 != (int *)0x0) {
          piVar7 = local_c8 + 1;
          DataMemoryBarrier(0x1b);
          do {
            ExclusiveAccess(piVar7);
            iVar3 = *piVar7;
            bVar1 = (bool)hasExclusiveAccess(piVar7);
          } while (!bVar1);
          *piVar7 = iVar3 + -1;
          DataMemoryBarrier(0x1b);
          if (iVar3 == 1) {
            piVar7 = local_c8 + 2;
            (**(code **)(*local_c8 + 8))(local_c8);
            DataMemoryBarrier(0x1b);
            do {
              ExclusiveAccess(piVar7);
              iVar3 = *piVar7;
              bVar1 = (bool)hasExclusiveAccess(piVar7);
            } while (!bVar1);
            *piVar7 = iVar3 + -1;
            DataMemoryBarrier(0x1b);
            if (iVar3 == 1) {
              (**(code **)(*piVar4 + 0xc))(piVar4);
            }
          }
        }
        FUN_0002b4ac(auStack_dc);
        FUN_000d1a10(iVar9);
        FUN_000d1a10(iVar8);
        *(undefined2 *)(param_1 + 0x78) = 1;
        return 1;
      }
    }
  }
  return 0;
}



//==== __stack_chk_fail @ 00027f1c [callee]

void __stack_chk_fail(void)

{
  (*(code *)PTR___stack_chk_fail_001747a8)();
  return;
}



//==== __aeabi_memcpy @ 00027f7c [callee]

void __aeabi_memcpy(void)

{
  (*(code *)PTR___aeabi_memcpy_001747c8)();
  return;
}



//==== FUN_0008343c @ 0008343c [callee]

void FUN_0008343c(int param_1)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  undefined4 local_20;
  int *local_1c;
  
  iVar2 = **(int **)(DAT_0008351c + DAT_00083518 + 0x8344c);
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



//==== operator.delete @ 00143040 [callee]

void operator_delete(void *param_1)

{
  operator_delete(param_1);
  return;
}



//==== FUN_0002b4ac @ 0002b4ac [callee]

int * FUN_0002b4ac(int *param_1)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  
  piVar4 = *(int **)(DAT_0002b578 + DAT_0002b574 + 0x2b4b8);
  *param_1 = DAT_0002b574 + 0x2b4b8 + DAT_0002b57c + 8;
  iVar2 = *piVar4;
  if (iVar2 != 0) {
    FUN_000d3064(iVar2,param_1 + 1);
  }
  param_1[1] = 0;
  piVar4 = (int *)param_1[2];
  param_1[2] = 0;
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
    piVar4 = (int *)param_1[2];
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
  }
  return param_1;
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



//==== FUN_00143d68 @ 00143d68 [callee]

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



//==== FUN_00048078 @ 00048078 [callee]

void FUN_00048078(int param_1)

{
  bool bVar1;
  int iVar2;
  int *piVar3;
  int *piVar4;
  undefined4 local_20;
  int *local_1c;
  
  iVar2 = **(int **)(DAT_00048158 + DAT_00048154 + 0x48088);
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



//==== FUN_00142e4c @ 00142e4c [callee]

int FUN_00142e4c(undefined4 *param_1,char *param_2)

{
  size_t sVar1;
  int iVar2;
  size_t __n;
  void *__s1;
  uint uVar3;
  
  __s1 = (void *)*param_1;
  sVar1 = strlen(param_2);
  uVar3 = *(uint *)((int)__s1 + -0xc);
  __n = sVar1;
  if (uVar3 <= sVar1) {
    __n = uVar3;
  }
  iVar2 = memcmp(__s1,param_2,__n);
  if (iVar2 == 0) {
    iVar2 = uVar3 - sVar1;
  }
  return iVar2;
}


