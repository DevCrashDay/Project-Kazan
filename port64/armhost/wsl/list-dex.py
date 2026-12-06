import os
import zipfile, sys
z = zipfile.ZipFile((os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + '/game/original/my_game.apk'))
for i in z.infolist():
    if i.filename.endswith('.dex'):
        print(i.filename, i.file_size)
