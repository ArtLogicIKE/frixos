"""Draw the Flap theme at Frixos atlas sizes. Requires Pillow."""
from pathlib import Path
import importlib.util, json, hashlib, math
from PIL import Image, ImageDraw, ImageFont

ROOT=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('low',ROOT.parent/'low-res-fonts'/'render.py')
low=importlib.util.module_from_spec(spec);spec.loader.exec_module(low)
S=4
WHITE=(255,255,255); EDGE=(68,68,68); TILE=(27,27,27); SEAM=(10,10,10)
SUN=(255,199,65); RAIN=(104,185,255); MOON=(170,205,255); CLOUD=(227,238,249); SNOW=(176,219,255)

def art(w,h):
 im=Image.new('RGB',(w*S,h*S));d=ImageDraw.Draw(im)
 return im,d
def coords(p):return tuple(round(x*S) for x in p)
def line(d,p,fill=WHITE,w=1):d.line([coords(q) for q in p],fill=fill,width=round(w*S),joint='curve')
def box(d,p,fill,outline=None,width=.5):d.rectangle(coords(p),fill=fill,outline=outline,width=max(1,round(width*S)))
def ellipse(d,p,fill,outline=None,width=1):d.ellipse(coords(p),fill=fill,outline=outline,width=max(1,round(width*S)))
def poly(d,p,fill=WHITE):d.polygon([coords(q) for q in p],fill=fill)
def finish(im,w,h):return im.resize((w,h),Image.Resampling.LANCZOS)
def tile(d,w,h):
 box(d,(1,1,w-2,h-2),TILE,EDGE)
 line(d,[(1,h/2),(w-2,h/2)],SEAM,.6)
 box(d,(0,h/2-1,1,h/2+1),(93,93,93));box(d,(w-2,h/2-1,w-1,h/2+1),(93,93,93))
def sheet(ims):
 out=Image.new('RGB',(sum(im.width for im in ims),ims[0].height));x=0
 for im in ims:out.paste(im,(x,0));x+=im.width
 return out

def digit(ch):
 # Split-flap cells: compact tile leaves a black intercell gutter. The face is
 # true neutral white; the seam stays dark over strokes, as on the real board.
 m=low.mask(ch,False,5.1)
 # Fit the glyph within the actual inner face, instead of touching the hinges.
 m=m.resize((15*S,33*S),Image.Resampling.LANCZOS)
 im,d=art(18,36);tile(d,18,36)
 im.paste(WHITE,(round(1.5*S),round(1.5*S)),m)
 d=ImageDraw.Draw(im);line(d,[(2,18),(16,18)],(67,67,67),.35)
 return finish(im,18,36)

def sun(d,x,y,r=3):
 ellipse(d,(x-r,y-r,x+r,y+r),SUN)
 for k in range(8):
  a=k*math.pi/4;line(d,[(x+(r+1)*math.cos(a),y+(r+1)*math.sin(a)),(x+(r+2.2)*math.cos(a),y+(r+2.2)*math.sin(a))],SUN,1)
def cloud(d,x=5,y=7):
 ellipse(d,(x+1,y+2,x+12,y+11),CLOUD);ellipse(d,(x+7,y-1,x+18,y+11),CLOUD)
 ellipse(d,(x+13,y+2,x+23,y+11),CLOUD);box(d,(x+4,y+6,x+20,y+11),CLOUD)
def weather(i):
 im,d=art(32,22);tile(d,32,22)
 if i==0:sun(d,16,11,4)
 elif i in (1,2):
  sun(d,22,6,3);cloud(d,3,8 if i==1 else 7)
 elif i==3:cloud(d,4,5)
 elif i in (4,5,6):
  cloud(d,4,2)
  if i==4:
   for x in (9,16,23):line(d,[(x,15),(x-1.5,19)],RAIN,1.5)
  elif i==5:poly(d,[(17,12),(13,17),(16,17),(14,20),(21,14),(18,14)],SUN)
  else:
   for x in (9,16,23):
    line(d,[(x-1.4,17),(x+1.4,17)],SNOW,1);line(d,[(x,15.5),(x,18.5)],SNOW,1)
 else:
  for y in (6,10,14,18):line(d,[(5,y),(26,y)],(174,195,210),1.3)
 return finish(im,32,22)

def moon(i):
 # A white disc clipped to a physical illuminated fraction, on a dark tile.
 im,d=art(14,14);tile(d,14,14)
 ellipse(d,(2,2,12,12),(63,65,66));phase=[0,.25,.5,.75,1,.75,.5,.25][i]
 if phase:
  disc=Image.new('L',im.size);dd=ImageDraw.Draw(disc);dd.ellipse(coords((2,2,12,12)),fill=255)
  pixels=disc.load()
  for yy in range(2*S,12*S+1):
   v=(yy/S-7)/5;edge=math.sqrt(max(0,1-v*v));term=(1-2*phase)*5*edge
   for xx in range(2*S,12*S+1):
    z=xx/S-7
    if (i<=4 and z<term) or (i>4 and z>-term):pixels[xx,yy]=0
  im.paste(WHITE,(0,0),disc)
 return finish(im,14,14)
def arrow(i):
 im,d=art(12,14);tile(d,12,14); dx,dy=[(0,1),(.707,.707),(1,0),(.707,-.707),(0,-1)][i]
 x,y=6,7;ex=x+dx*3.5;ey=y+dy*3.5
 line(d,[(x-dx*3,y-dy*3),(ex,ey)],WHITE,1.6)
 line(d,[(ex-dx*2.7-dy*2,ey-dy*2.7+dx*2),(ex,ey),(ex-dx*2.7+dy*2,ey-dy*2.7-dx*2)],WHITE,1.3)
 return finish(im,12,14)

def supporting():
 out={}
 im,d=art(4,4);ellipse(d,(.7,.7,3.3,3.3),WHITE);out['dot']=finish(im,4,4)
 symbols=[]
 for pm in (False,True):
  im,d=art(10,24);tile(d,10,24)
  if pm:
   ellipse(d,(2,8,8,15),MOON);ellipse(d,(4,7,9,13),TILE)
  else:sun(d,5,12,2)
  symbols.append(finish(im,10,24))
 out['ampm']=sheet(symbols)
 f=ImageFont.truetype('C:/Windows/Fonts/arialbd.ttf',7*S)
 parts=[]
 for label in ('AM','PM'):
  im,d=art(10,24);tile(d,10,24)
  for y,ch in ((4,label[0]),(12,'M')):d.text(coords((2,y)),ch,font=f,fill=SUN if label=='AM' else MOON,stroke_width=0)
  parts.append(finish(im,10,24))
 out['ampmtext']=sheet(parts)
 # These atlases are primarily legibility aids: neutral white text, black ground.
 im,d=art(24,24)
 for x,top,bottom in ((0,'mg','dL'),(12,'mm','L')):
  d.text(coords((x,0)),top,font=f,fill=WHITE);line(d,[(x+1,11),(x+10,11)],WHITE,.6);d.text(coords((x+2,12)),bottom,font=f,fill=WHITE)
 out['units']=finish(im,24,24)
 im,d=art(20,20);tile(d,20,20)
 for r in (4,7,10):d.arc(coords((10-r,14-r,10+r,14+r)),220,320,fill=WHITE,width=S)
 line(d,[(3,3),(17,17)],WHITE,1.5);out['wifi-off']=finish(im,20,20)
 im,d=art(32,32);tile(d,32,32)
 for k in range(8):
  a=k*math.pi/4;line(d,[(16+8*math.cos(a),16+8*math.sin(a)),(16+12*math.cos(a),16+12*math.sin(a))],WHITE,3)
 ellipse(d,(7,7,25,25),WHITE);ellipse(d,(12,12,20,20),TILE);out['settings']=finish(im,32,32)
 im,d=art(32,32);tile(d,32,32)
 for x in (7,15,23):
  for y in (7,15,23):box(d,(x-2,y-2,x+2,y+2),WHITE)
 out['grid']=finish(im,32,32)
 # Glucose atlas has four distinct colored states (existing firmware semantics).
 im,d=art(56,20)
 for i,c in enumerate(((255,92,92),(114,242,135),(98,183,255),WHITE)):
  x=14*i;poly(d,[(x+7,1),(x+2,11),(x+3,16),(x+7,19),(x+11,16),(x+12,11)],c)
  if i<3:line(d,[(x+7,7),(x+7,13)],(18,20,22),1.1)
 out['glucose']=finish(im,56,20)
 # Graph.jpg is a user-interface palette asset, not live plotted data.
 im,d=art(180,80)
 for x in range(10,180,20):line(d,[(x,5),(x,75)],(38,42,44),.5)
 for y in range(10,80,15):line(d,[(5,y),(175,y)],(38,42,44),.5)
 line(d,[(5,58),(25,46),(42,49),(60,32),(80,36),(105,25),(128,36),(150,18),(175,23)],WHITE,1.5)
 out['graph']=finish(im,180,80)
 return out

def main():
 ROOT.mkdir(exist_ok=True)
 assets={'font':sheet([digit(ch) for ch in '0123456789-CF']),
         'weather':sheet([weather(i) for i in range(8)]),
         'moon':sheet([moon(i) for i in range(8)]),
         'trend':sheet([arrow(i) for i in range(5)])}
 assets.update(supporting())
 expected={'font':(234,36),'weather':(256,22),'moon':(112,14),'trend':(60,14),'ampm':(20,24),'ampmtext':(20,24),'dot':(4,4),'units':(24,24),'wifi-off':(20,20),'settings':(32,32),'grid':(32,32),'glucose':(56,20),'graph':(180,80)}
 checks={}
 for name,im in assets.items():
  assert im.size==expected[name],name
  for ext in ('png','jpg'):
   path=ROOT/f'flap-{name}.{ext}'
   im.save(path,**({'quality':100,'subsampling':0} if ext=='jpg' else {}))
   with Image.open(path) as f:assert f.size==expected[name];f.verify()
   checks[path.name]=hashlib.sha256(path.read_bytes()).hexdigest()
 (ROOT/'validation.json').write_text(json.dumps({'sizes':expected,'sha256':checks},indent=2))
 make_preview(assets)
 print('Verified 13 atlases, PNG/JPEG, fixed atlas dimensions.')

def make_preview(a):
 import importlib.util
 sp=importlib.util.spec_from_file_location('layout',ROOT.parent/'font-concepts'/'render_concepts.py')
 lay=importlib.util.module_from_spec(sp);sp.loader.exec_module(lay)
 lay.ROOT=ROOT;lay.THEMES={'flap':{'title':'Flap','subtitle':'White departure-board theme','ink':WHITE,'blue':(194,194,194)}}
 # Use the atlas itself for phase previews.
 lay.moon=lambda theme,i,size=14: a['moon'].crop((i*14,0,(i+1)*14,14)).resize((size,size),Image.Resampling.NEAREST)
 f=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',20)
 board=Image.new('RGB',(1100,920),(24,27,31));d=ImageDraw.Draw(board)
 d.text((20,15),'FLAP  /  COMPLETE THEME',font=f,fill=WHITE)
 board.paste(a['font'].resize((936,144),Image.Resampling.NEAREST),(20,50))
 d.text((20,208),'WEATHER: CLEAR / FEW CLOUDS / SCATTERED / OVERCAST / RAIN / THUNDER / SNOW / FOG',font=f,fill=WHITE)
 board.paste(a['weather'].resize((1024,88),Image.Resampling.NEAREST),(20,240))
 d.text((20,342),'MOON PHASES          TREND ARROWS          AM / PM',font=f,fill=WHITE)
 for x,n in ((20,'moon'),(510,'trend'),(810,'ampm')):
  im=a[n];board.paste(im.resize((im.width*4,im.height*4),Image.Resampling.NEAREST),(x,375))
 d.text((20,490),'WIFI / UNITS / GLUCOSE / SETTINGS / GRID',font=f,fill=WHITE)
 x=20
 for n in ('wifi-off','units','glucose','settings','grid'):
  im=a[n];board.paste(im.resize((im.width*4,im.height*4),Image.Resampling.NEAREST),(x,525));x+=im.width*4+20
 d.text((20,685),'DAY / NIGHT / WEATHER — 128 × 128 SCENES, ENLARGED',font=f,fill=WHITE)
 for x,kind in ((20,'day'),(300,'night'),(580,'weather')):
  im=lay.scene('flap',kind,a)
  # Shared scene helper's default colon is cream; render it as the theme's
  # actual white dot artwork instead.
  pixels=im.load()
  for yy in range(im.height):
   for xx in range(im.width):
    if pixels[xx,yy]==(244,225,184):pixels[xx,yy]=WHITE
  im.save(ROOT/(kind+'-128.png'))
  board.paste(im.resize((192,192),Image.Resampling.NEAREST),(x,720))
 board.save(ROOT/'theme-preview.png')

if __name__=='__main__':main()
