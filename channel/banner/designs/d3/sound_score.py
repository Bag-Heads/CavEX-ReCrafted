"""Original sound design studies, mono 16 kHz. Run from the CaveWii_v2 project root. No WAD or game build."""
import sys, math, json, wave, hashlib
from pathlib import Path
import numpy as np
import scipy.signal as ss
sys.dont_write_bytecode=True
sys.path[:0]=[str(Path.cwd()/'channel/banner'),str(Path.cwd()/'channel/tools')]
import mkbanner as b
import validate_wad as v
out=Path(__file__).resolve().parent
src=Path('C:/tmp/cavex-jobs/fix012-1104/wii/chan44/opening.bnr').read_bytes()
assert hashlib.sha256(src).hexdigest()=='2dbdb9b9fcbcbf220556bb5e18d0731b0c313781c9a906866571bf49fa2c1772'
art=v.check_imet(src)
R=16000
T=2*math.pi
stats=[]
def wav(path,samples):
    with wave.open(str(out/path),'wb') as f:
        f.setparams((1,2,R,0,'NONE',''))
        f.writeframes(np.asarray(samples,dtype='<i2').tobytes())
def note(m):return 440*2**((m-69)/12)
class Cue:
    def __init__(self,name,samples,loop=None):
        self.name=name
        self.y=np.zeros(samples)
        self.loop=loop
        self.rng=np.random.default_rng(1214)
    def add(self,sec,x):
        idx=round(sec*R)+np.arange(len(x))
        if self.loop is not None:
            idx=np.where(idx>=len(self.y), self.loop+(idx-self.loop)%(len(self.y)-self.loop),idx)
        ok=(idx>=0)&(idx<len(self.y))
        np.add.at(self.y,idx[ok],x[ok])
    def hit(self,sec,m,vol=1,style='wood',decay=.22):
        t=np.arange(round(R*min(decay*8,7)))/R
        f=note(m)
        ratios,weights,att={
            'wood':([1,2.004,3.97,5.35],[.88,.32,.27,.09],.0022),
            'felt':([1,2.002,3.005,4.008,5.02],[.92,.34,.13,.07,.025],.008),
            'bell':([1,2.001,3.01,4.19,5.43],[.83,.27,.12,.085,.035],.004),
            'stone':([1,1.538,2.577,3.873,5.13],[.9,.55,.34,.12,.14],.0016),
            'pad':([1,1.005,2.001],[.63,.37,.17],.26),
            'bass':([1,2,3.01],[1,.31,.095],.012)
        }[style]
        h=np.zeros_like(t)
        for i,(r,w) in enumerate(zip(ratios,weights)):
            if f*r<7100:
                h+=w*np.sin(T*r*f*t+.16*r*(1-np.exp(-t/.011)))*np.exp(-t*(1+i*.55)/decay)
        if style in ('wood','stone','felt'):
            noise=ss.sosfilt(ss.butter(2,[650,3600],'bandpass',fs=R,output='sos'),self.rng.normal(size=t.size))
            h+=noise*np.exp(-t/.012)*(.065 if style=='felt' else .46)
        self.add(sec,vol*h*(1-np.exp(-t/att))*np.minimum(1,(t[-1]-t)/.05))
    def air(self,sec,dur,vol,lo,hi):
        t=np.arange(round(R*dur))/R
        hiss=ss.sosfilt(ss.butter(3,[lo,hi],'bandpass',fs=R,output='sos'),self.rng.normal(size=len(t)))
        self.add(sec,vol*hiss*np.sin(math.pi*t/dur)**2)
    def render(self):
        # Short, diffuse early reflections. Wrap tails only in the loop region.
        dry=self.y.copy()
        for sec,g in [(.041,.098),(.063,.089),(.098,-.064),(.141,.061),(.187,.048),(.23,-.027),(.326,.024),(.485,.017)]:
            self.add(sec,g*dry)
        if self.loop is None:self.y[-3200:]*=np.linspace(1,0,3200)**2
        pcm=np.rint(self.y*(15500/max(abs(self.y)))).astype(np.int16)
        name=self.name
        wav(name+'-source.wav',pcm)
        hz,pcm=b.read_wav_pcm(str(out/(name+'-source.wav')))
        encoded=b.make_bns(rate=hz,pcm=[pcm],loop_start=self.loop)
        snd=b.imd5(encoded)
        msg=v.check_sound_bin(snd,want_sound=True,want_loop=self.loop)
        # Test actual IMET and U8 overhead with the reference visuals in memory only.
        files={**art,'meta/sound.bin':snd}
        head=b.make_imet(tuple(len(files['meta/'+n+'.bin'])-b.IMD5_HEADER for n in ('icon','banner','sound')))
        opening=head+b.make_u8(files)
        assert len(opening)<=450000 and v.check_imet(opening)==files
        hz,ch=v.decode_bns(encoded)
        assert hz==R and len(ch)==1 and len(ch[0])==len(pcm)
        x=np.array(ch[0],dtype=float)
        assert max(abs(x))<32767
        wav(name+'.wav',x)
        rec=dict(name=name,samples=len(x),seconds=len(x)/hz,loop_sample=self.loop,sound_bytes=len(snd),opening_bytes=len(opening),peak_dbfs=round(20*np.log10(max(abs(x))/32768),2),rms_dbfs=round(20*np.log10(np.std(x)/32768),2),status=msg)
        if self.loop is not None:
            seam=abs(x[self.loop]-x[-1])
            around=np.r_[np.diff(x[-800:]),np.diff(x[self.loop:self.loop+800])]
            rec.update(seam_step=int(seam),nearby_p99_step=round(np.percentile(abs(around),99),1))
            wav(name+'-repeats.wav',np.r_[x,x[self.loop:],x[self.loop:]])
        stats.append(rec)
        print(rec,flush=True)
def chord_bed(c,voices):
    # Exact integer cycles and slow amplitude modulation allow any phrase to ring over the join.
    u=np.arange(len(c.y))/len(c.y)
    for j,(m,g,phase) in enumerate(voices):
        k=round(note(m)*len(c.y)/R)
        mod=1+.21*np.sin(T*u+phase)+.14*np.cos(2*T*u+phase)
        c.y+=g*mod*(.80*np.sin(T*k*u+phase)+.23*np.sin(T*(k+3)*u+phase+.4)+.108*np.sin(T*(k*2+1)*u+phase)+.045*np.sin(T*(k*3-1)*u))
def seam(c):
    # Use a near-zero crossing in the first few milliseconds, with low local slope.
    window=np.r_[c.y[-96:],c.y[:96]]
    z=np.argmin(np.abs(window[1:]+window[:-1])/2+np.abs(np.diff(window))*.38)
    c.y=np.roll(c.y,95-int(z))
    c.render()

# Four Stops. D major pentatonic, four 80 BPM bars.
c=Cue('01-Four-Stops',191996,0)
chord_bed(c,[(38,.19,0.25),(50,.125,1.49),(57,.11,1.02),(64,.04,2.88),(66,.044,1.84),(71,.022,.25)])
for i,(root,third,pair) in enumerate([(50,66,69),(47,62,71),(45,64,69),(43,62,66)]):
    sec=i*3
    c.hit(sec+.025,root,.245,'felt',1.04)
    c.hit(sec+.047,third,.39,'wood',.28)
    c.hit(sec+.069,third+12,.105,'bell',.47)
    c.hit(sec+1.13,pair,.235,'felt',.55)
    c.hit(sec+1.152,pair+12,.058,'bell',.55)
    c.hit(sec+1.51,root+12,.128,'felt',.62)
for sec,m,g in [(.78,64,.17),(2.27,74,.19),(4.90,69,.17),(5.27,66,.14),(6.79,71,.14),(8.27,64,.21),(9.77,59,.15),(11.26,64,.16),(11.63,57,.09)]:
    c.hit(sec,m,g,'felt',.39)
c.air(4.5,1.95,.015,480,1900)
c.air(9.4,2.4,.014,570,1600)
seam(c)

# One Phrase per Stop. Four 4/4 bars, 106 2/3 BPM. Rounded wood, felt and muted stone.
c=Cue('02-One-Phrase',144004,0)
chord_bed(c,[(45,.144,1.12),(52,.085,.37),(59,.064,2.02)])
beat=len(c.y)/(16*R)
for i,root in enumerate((45,42,38,40)):
    sec=i*beat*4
    c.hit(sec+.015,root,.46,'bass',.55)
    c.hit(sec+.028,root+12,.25,'wood',.16)
    c.hit(sec+beat*2+.05,root+19,.165,'felt',.55)
    c.hit(sec+beat*2.25,root+12,.093,'stone',.065)
for n,m,g in [(0,64,.36),(.5,69,.23),(1.5,71,.22),(2,73,.41),(3.5,76,.16),(4,73,.3),(5.5,69,.20),(6,66,.25),(7,64,.14),(8,62,.28),(8.5,66,.173),(9.5,69,.22),(10,71,.32),(12,68,.205),(13.5,66,.16),(14,64,.28),(15.5,59,.108)]:
    c.hit(n*beat+.06,m,g,'wood',.21)
    c.hit(n*beat+.073,m+12,g*.32,'bell',.28)
c.hit(1.267,51,.19,'stone',.062)
seam(c)

# Cave Air. Wind through a narrow opening, water and distant heat.
c=Cue('03-Cave-Air',256004,0)
u=np.arange(len(c.y))/len(c.y)
def wind(low,high,level,phase):
    raw=c.rng.normal(size=len(u))
    a=ss.sosfilt(ss.butter(3,[low,high],fs=R,btype='bandpass',output='sos'),np.r_[raw[-6000:],raw])[6000:]
    c.y+=level*a/np.std(a)*(.84+.16*np.sin(T*u*2+phase)+.18*np.cos(T*u+phase))
wind(90,169,.079,1)
wind(250,470,.044,2.3)
wind(803,1070,.016,3.5)
wind(1430,2900,.009,2)
for t0,freq,g in [(.42,812,.24),(.65,990,.105),(1.35,555,.13),(4.04,690,.16),(7.8,887,.22),(8.11,928,.14),(12.4,658,.21),(14.09,748,.15)]:
    t=np.arange(5900)/R
    x=g*np.sin(T*freq*(t-.009*(1-np.exp(-t/.019))))*(1-np.exp(-t/.0025))*np.exp(-t/.035)
    for delay,w in [(0,1),(.09,.23),(.175,.16),(.232,.1),(.32,.06)]:
        c.add(t0+delay,x*w)
for i in range(39):
    sec=c.rng.uniform(0,16)
    c.air(sec,c.rng.uniform(.01,.09),c.rng.uniform(.012,.067),600,3500)
seam(c)
(out/'measurements.json').write_text(json.dumps(stats,indent=2)+'\n',encoding='utf-8')

