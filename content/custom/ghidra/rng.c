
//==== FUN_000d150c @ 000d150c size 40

void FUN_000d150c(int *param_1,int param_2)

{
  int iVar1;
  int iVar2;
  int iVar3;
  
  iVar1 = param_2 * 0x41c64e6d + 0x3039;
  iVar2 = iVar1 * 0x41c64e6d + 0x3039;
  iVar3 = iVar2 * 0x41c64e6d + 0x3039;
  *param_1 = iVar1;
  param_1[1] = iVar2;
  param_1[2] = iVar3;
  param_1[3] = iVar3 * 0x41c64e6d + 0x3039;
  return;
}



//==== FUN_000d4ee0 @ 000d4ee0 size 220

uint FUN_000d4ee0(undefined4 param_1,uint param_2,uint param_3)

{
  uint uVar1;
  undefined4 uVar2;
  undefined4 uVar3;
  int iVar4;
  uint uVar5;
  uint uVar6;
  uint uVar7;
  uint uVar8;
  
  if (param_3 != param_2) {
    param_3 = param_3 - param_2;
    if (param_3 == 0x7fffffff) {
      uVar1 = FUN_000d1534(param_1);
    }
    else if ((int)param_3 < 0) {
      uVar6 = param_3 >> 0x1f;
      if ((param_3 & 0x7fffffff) == 0x7fffffff) {
        uVar6 = 1 - ((int)param_3 >> 0x1f);
      }
      do {
        uVar8 = 0;
        uVar7 = 1;
        uVar1 = uVar6;
        if (param_3 != 0xffffffff) {
          uVar1 = param_3 + 1 >> 0x1f;
        }
        if (uVar1 != 0) {
          do {
            iVar4 = FUN_000d1534(param_1);
            uVar8 = iVar4 * uVar7 + uVar8;
            if (uVar7 * 0x7fffffff == (param_3 + 1) - uVar7) {
              return uVar8;
            }
            uVar7 = uVar7 * -0x80000000;
          } while (uVar7 <= uVar1);
        }
        uVar2 = __udivsi3(param_3,uVar7);
        uVar1 = FUN_000d4ee0(param_1,0,uVar2);
        uVar5 = __udivsi3(0xffffffff,uVar7);
      } while (((uVar5 < uVar1) || (uVar1 = uVar1 * uVar7 + uVar8, uVar1 < uVar8)) ||
              (param_3 < uVar1));
    }
    else {
      uVar2 = __udivsi3(0x80000000,param_3 + 1);
      do {
        uVar3 = FUN_000d1534(param_1);
        uVar1 = __udivsi3(uVar3,uVar2);
      } while (param_3 < uVar1);
    }
    param_3 = uVar1 + param_2;
  }
  return param_3;
}



//==== FUN_000d1534 @ 000d1534 size 36

uint FUN_000d1534(uint *param_1)

{
  uint uVar1;
  uint uVar2;
  
  uVar1 = *param_1;
  uVar2 = param_1[3];
  param_1[3] = param_1[2];
  param_1[2] = param_1[1];
  uVar2 = uVar2 ^ uVar2 << 0xb;
  param_1[1] = uVar1;
  uVar1 = uVar1 ^ (int)uVar1 >> 0x13 ^ uVar2 ^ (int)uVar2 >> 8;
  *param_1 = uVar1;
  return uVar1 & 0x7fffffff;
}


