import array,sys
a=array.array('h',open(sys.argv[1],'rb').read()); b=array.array('h',open(sys.argv[2],'rb').read())
def first(x):
    for i,v in enumerate(x):
        if v: return i - (i % 2)   # frame-aligned
    return None
ia,ib=first(a),first(b)
if ia is None or ib is None: print("silent", ia, ib); sys.exit()
n=min(len(a)-ia,len(b)-ib)
eq=0; fd=None
for k in range(n):
    if a[ia+k]==b[ib+k]: eq+=1
    elif fd is None: fd=k
print(f"onset emu={ia} hle={ib}; aligned {n} samples ({n/88200:.1f}s): identical {eq}/{n}" + ("" if fd is None else f", first diff at +{fd} ({fd/88200:.2f}s)"))
