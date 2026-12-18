#!/usr/bin/python3
"""Keypad task switcher. Only user-owned application processes are eligible."""
import os
from pathlib import Path
import signal
import subprocess
import time

APPS=set("contacts networks files themes camera music email alarm calendar irc tox quagr gps sms webarchy smallweb ringtones wallpapers locale kbd rpn qr".split())
GAMES=set("remedy gambatte snake tetris scoundrel".split())

def choose(title, rows):
    r=subprocess.run(['dmenu','-i','-p',title],input='\n'.join(rows)+'\n',text=True,capture_output=True)
    return r.stdout.rstrip('\n') if not r.returncode else ''

def sample():
    rows={}
    for line in Path('/proc/stat').read_text().splitlines():
        k,*v=line.split()
        if k in ('cpu0','cpu1','cpu2','cpu3'):
            n=list(map(int,v[:8]))
            rows[k]=(sum(n),n[3]+n[4])
    return rows

def stats():
    m={s.split(':')[0]:int(s.split()[1]) for s in Path('/proc/meminfo').read_text().splitlines()}
    a=sample()
    time.sleep(.18)
    b=sample()
    rows=['RAM %d/%d MiB'%((m['MemTotal']-m['MemAvailable'])//1024,m['MemTotal']//1024),
          'Swap %d/%d MiB'%((m['SwapTotal']-m['SwapFree'])//1024,m['SwapTotal']//1024)]
    for line in Path('/proc/swaps').read_text().splitlines():
        if 'zram' in line:
            v=line.split()
            rows.append('zram %d/%d MiB'%(int(v[3])//1024,int(v[2])//1024))
    for n in range(4):
        k='cpu'+str(n)
        val='offline'
        if k in a and k in b:
            val='%d%%'%(100-100*(b[k][1]-a[k][1])//max(1,b[k][0]-a[k][0]))
        rows.append(k.upper()+' '+val)
    for z in Path('/sys/class/thermal').glob('thermal_zone*'):
        try:
            if any(t in (z/'type').read_text().lower() for t in ('cpu','tsens','soc')):
                rows.append('CPU %.1f °C'%(int((z/'temp').read_text())/1000))
                break
        except (OSError,ValueError):
            pass
    return rows

def apps():
    for p in Path('/proc').glob('[0-9]*'):
        try:
            if p.stat().st_uid!=os.getuid(): continue
            exe=os.readlink(p/'exe')
            argv=(p/'cmdline').read_bytes().decode().split('\0')
            name=Path(exe).name
            if exe=='/usr/bin/dwm-plugin':
                name=Path(argv[0]).name.removeprefix('x')
                if name not in APPS and len(argv)>1: name=argv[1]
                if name not in APPS: continue
            elif exe=='/usr/lib/jvm/java-1.8-openjdk/bin/java' and '/usr/share/freej2me/freej2me.jar' in argv:
                name='FreeJ2ME'
            elif name not in GAMES or exe!='/usr/bin/'+name: continue
            yield name+' '+p.name,(int(p.name),(p/'stat').read_text().rsplit(')',1)[1].split()[19])
        except (OSError,ValueError,IndexError):
            pass

def main():
    while True:
        current=dict(apps())
        action=choose('Tarefas',list(current)+['Atualizar','Htop','Fechar tudo']+stats())
        if not action: return
        if action=='Htop': os.execlp('sxmo_terminal.sh','sxmo_terminal.sh','htop')
        if action!='Fechar tudo' and action not in current: continue
        options=['Cancelar','Fechar'] if action=='Fechar tudo' else ['Cancelar','Fechar','Forçar encerramento']
        op=choose(action,options)
        if op not in options[1:]: continue
        for label,identity in current.items():
            if action not in ('Fechar tudo',label): continue
            if dict(apps()).get(label)!=identity: continue
            try: os.kill(identity[0],signal.SIGKILL if op=='Forçar encerramento' else signal.SIGTERM)
            except ProcessLookupError: pass
        time.sleep(.25)

if __name__=='__main__': main()
