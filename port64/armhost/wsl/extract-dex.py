import zipfile, sys, os
apk = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/game/original/my_game.apk')
out = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/port64/armhost/apk/dex')
os.makedirs(out, exist_ok=True)
z = zipfile.ZipFile(apk)
for name in ('classes.dex', 'classes2.dex'):
    with z.open(name) as src, open(os.path.join(out, name), 'wb') as dst:
        dst.write(src.read())
    print(name, os.path.getsize(os.path.join(out, name)))
