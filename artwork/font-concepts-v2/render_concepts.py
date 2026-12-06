"""Construction-led Frixos concepts: handmade paths, no font-based numerals."""
from pathlib import Path
import importlib.util, math, json, io, hashlib
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

ROOT=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('v1',ROOT.parent/'font-concepts'/'render_concepts.py')
v1=importlib.util.module_from_spec(spec);spec.loader.exec_module(v1)
S=8
THEMES={
 'dreamsky':{'title':'Dreamsky / Cloudbuilt','subtitle':'Billowing numerals made of clouds','ink':(255,244,211),'blue':(110,186,235),'sun':(255,218,131),'accent':(183,211,249)},
 'living-reef':{'title':'Living Reef','subtitle':'Branching coral and bioluminescence','ink':(170,255,231),'blue':(70,218,238),'sun':(242,177,252),'accent':(167,105,245)},
 'impossible-fold':{'title':'Impossible Fold','subtitle':'Overlapping folded ribbon panels','ink':(255,235,196),'blue':(54,151,219),'sun':(255,197,84),'accent':(255,113,83)},
 'solstice-workshop':{'title':'Solstice Workshop','subtitle':'Glass ornaments, candy and snowy pine','ink':(255,231,160),'blue':(109,221,177),'sun':(255,198,68),'accent':(242,77,91)},
}

class A:
 def __init__(self,w,h,mode='RGB'):
  self.w=w;self.h=h;self.im=Image.new(mode,(w*S,h*S));self.d=ImageDraw.Draw(self.im)
 def line(self,pts,c,w=1):self.d.line([(round(x*S),round(y*S)) for x,y in pts],fill=c,width=round(w*S),joint='curve')
 def ellipse(self,b,c):self.d.ellipse(tuple(round(x*S) for x in b),fill=c)
 def poly(self,p,c):self.d.polygon([(round(x*S),round(y*S)) for x,y in p],fill=c)
 def rect(self,b,c):self.d.rectangle(tuple(round(x*S) for x in b),fill=c)
 def arc(self,b,s,e,c,w=1):self.d.arc(tuple(round(x*S) for x in b),s,e,fill=c,width=round(w*S))
 def final(self):return self.im.resize((self.w,self.h),Image.Resampling.LANCZOS)

def save(im,path):
 path.parent.mkdir(parents=True,exist_ok=True);b=io.BytesIO()
 im.save(b,format='JPEG' if path.suffix=='.jpg' else 'PNG',**({'quality':100,'subsampling':0} if path.suffix=='.jpg' else {}))
 t=path.with_suffix(path.suffix+'.tmp');t.write_bytes(b.getvalue());t.replace(path)

def arc(cx,cy,rx,ry,start,end,n=28):
 return [(cx+rx*math.cos(t),cy+ry*math.sin(t)) for t in np.linspace(math.radians(start),math.radians(end),n)]

def paths(char,style):
 # Centre-line geometry only. Each material creates its own silhouette below.
 if style=='impossible-fold':
  p={
  '0':[[(6,4),(12,4),(14,8),(14,28),(11,32),(5,32),(3,28),(3,8),(6,4)]],
  '1':[[(4,10),(10,4),(10,32)],[(5,32),(15,32)]],
  '2':[[(3,8),(7,4),(13,4),(14,12),(4,27),(3,32),(15,32)]],
  '3':[[(3,4),(14,4),(14,14),(8,18),(14,21),(14,32),(3,32)]],
  '4':[[(12,32),(12,4),(3,23),(15,23)]],
  '5':[[(15,4),(4,4),(4,17),(13,17),(14,21),(14,32),(3,32)]],
  '6':[[(14,4),(6,4),(3,12),(3,29),(6,32),(13,32),(14,21),(10,18),(3,19)]],
  '7':[[(3,4),(15,4),(6,32)]],
  '8':[[(6,4),(12,4),(14,8),(13,13),(5,23),(3,28),(6,32),(12,32),(15,28),(13,23),(5,13),(3,8),(6,4)]],
  '9':[[(14,17),(6,17),(3,13),(3,7),(6,4),(12,4),(14,7),(14,25),(10,32),(4,32)]],
  '-':[[(3,18),(15,18)]],
  'C':[[(13,15),(6,15),(3,19),(3,29),(6,32),(14,32)]],
  'F':[[(4,32),(4,15),(14,15)],[(4,23),(12,23)]]}
  return p[char]
 # Broad rounded/cloud forms: designed to retain large clear counters.
 p={
 '0':[arc(8.5,18,5,13,-90,270)],
 '1':[[(4,10),(9,5),(9,31)],[(4,31),(14,31)]],
 '2':[arc(8.5,10,5.2,5.5,190,360)+[(13,14),(4,29),(4,31),(14,31)]],
 '3':[arc(8,10,5.7,6,-130,90)+arc(8,25,5.7,6,-90,135)],
 '4':[[(12,31),(12,5),(3.5,23),(14,23)]],
 '5':[[(14,5),(4,5),(4,17),(9,17)]+arc(8.5,24,5,7,-90,140)],
 '6':[[(13,5),(8,5),(4,12),(3.5,22)]+arc(8.5,24,5,7,180,540)],
 '7':[[(3.5,5),(14,5),(6,31)]],
 '8':[arc(8.5,10.5,4.4,5.5,-90,270),arc(8.5,25,5.1,6,-90,270)],
 '9':[arc(8.5,11,5,6,-90,270),[(13.5,11),(13,23),(10,29),(5,31)]],
 '-':[[(3.5,18),(14,18)]],
 'C':[arc(9,24,5,8,-50,-310)],
 'F':[[(4,32),(4,16),(14,16)],[(4,24),(12,24)]]}
 if style=='solstice-workshop':
  p['0']=[arc(8.5,20,5.6,11,-90,270)]
  p['8']=[arc(8.5,13,4.5,5,-90,270),arc(8.5,25.5,5.6,6,-90,270)]
  p['1']=[arc(7,9,3.3,3.5,190,360)+[(10.3,31)],[(5,31),(14,31)]]
 return p[char]

def resample(poly,spacing=1.9):
 out=[];carry=0
 for q,r in zip(poly,poly[1:]):
  length=math.dist(q,r);n=max(1,math.ceil(length/spacing))
  out.extend([(q[0]+(r[0]-q[0])*k/n,q[1]+(r[1]-q[1])*k/n) for k in range(n)])
 out.append(poly[-1]);return out

def cloudstroke(a,poly,width,seed=0):
 pts=resample(poly,4.4 if width>3 else 1.7)
 # Union of variable-radius lobes: shaded lower mass, highlighted upper caps.
 radii=[width/2*(1.02+.18*math.sin(i*2.1+seed)) for i in range(len(pts))]
 for (x,y),r in zip(pts,radii):a.ellipse((x-r,y-r,x+r,y+r),(111,174,220))
 for (x,y),r in zip(pts,radii):a.ellipse((x-r*.9,y-r,x+r*.86,y+r*.62),(208,232,244))
 for i,((x,y),r) in enumerate(zip(pts,radii)):
  if i%2==0:a.ellipse((x-r*.72,y-r*.91,x+r*.45,y+r*.06),(255,249,223))

def reefstroke(a,poly,width=2.2,branches=True,seed=0):
 pts=resample(poly,1)
 # Wavering stems, with forked shoots outside the main reading path.
 pts=[(x+.24*math.sin(i*.9+seed),y+.17*math.sin(i*1.3)) for i,(x,y) in enumerate(pts)]
 a.line(pts,(116,73,180),width+1.6);a.line(pts,(52,204,218),width+.7);a.line(pts,(173,255,226),width*.62)
 if branches:
  for i in range(3,len(pts)-3,9):
   x,y=pts[i];px,py=pts[i-2];nx,ny=pts[i+2];dx=nx-px;dy=ny-py;n=max(.1,math.hypot(dx,dy))
   sign=1 if (-dy*(x-8.5)+dx*(y-18))>=0 else -1;ox=-dy/n*sign;oy=dx/n*sign
   tx,ty=np.clip(x+ox*3.2,1,16.5),np.clip(y+oy*3.2,1,34)
   a.line([(x,y),(tx,ty)],(61,222,226),1.4)
   a.line([(tx,ty),(np.clip(tx+ox*.9+dx/n*1.3,1,16.5),np.clip(ty+oy*.9+dy/n*1.3,1,34))],(186,255,225),1)
   a.line([(tx,ty),(np.clip(tx+ox*.9-dx/n*1.3,1,16.5),np.clip(ty+oy*.9-dy/n*1.3,1,34))],(164,124,246),1)

def reef_forks(a,char):
 # Deliberate coral growth occupies the open margins of each numeral.
 forks={
 '0': [[(8,5),(7,2),(4,1)],[(8,5),(10,2),(13,1)]],
 '1': [[(9,15),(5,12),(3,8)],[(5,12),(2,13)],[(9,24),(13,20),(15,16)],[(13,20),(16,22)],[(9,8),(12,4),(15,3)]],
 '2': [[(9,21),(13,21),(15,18)],[(13,21),(16,24)],[(4,30),(2,26),(1,23)]],
 '3': [[(13,24),(16,21),(16,18)],[(4,5),(2,3),(1,1)],[(4,31),(2,34),(1,32)]],
 '4': [[(12,14),(15,11),(16,7)],[(15,11),(16,14)],[(12,29),(15,31),(16,34)]],
 '5': [[(4,12),(1,9),(1,6)],[(13,23),(16,20),(16,16)],[(16,20),(14,18)]],
 '6': [[(5,10),(2,7),(1,3)],[(2,7),(4,4)],[(13,26),(16,29),(16,32)]],
 '7': [[(10,17),(14,17),(16,13)],[(14,17),(16,20)],[(7,27),(3,26),(1,23)]],
 '8': [[(8,5),(5,2),(2,1)],[(8,5),(11,2),(14,1)],[(13,26),(16,29),(16,32)]],
 '9': [[(4,9),(1,6),(1,3)],[(13,23),(16,21),(16,17)],[(6,31),(3,34),(1,32)]],
 '-': [],
 'C': [[(4,24),(1,22),(1,18)],[(11,17),(14,13),(16,12)]],
 'F': [[(4,29),(1,32),(1,34)],[(11,24),(14,27),(16,26)]]}
 for p in forks[char]:
  a.line(p,(86,61,142),2.9);a.line(p,(60,220,213),1.7)
  a.line([(x-.2,y-.3) for x,y in p],(185,255,223),.65)
  x,y=p[-1];a.ellipse((x-.7,y-.7,x+.7,y+.7),(181,133,240))

def foldstroke(a,poly,width=4.3):
 # Each planar strip has its own silhouette and crease. Visible overlaps,
 # chamfered outer ends and tucked-under blue panels embody folded paper.
 for i,(p,q) in enumerate(zip(poly,poly[1:])):
  dx=q[0]-p[0];dy=q[1]-p[1];n=max(.01,math.hypot(dx,dy));nx=-dy/n;ny=dx/n;r=width/2
  pts=[(p[0]+nx*r,p[1]+ny*r),(q[0]+nx*r,q[1]+ny*r),(q[0]-nx*r,q[1]-ny*r),(p[0]-nx*r,p[1]-ny*r)]
  a.poly(pts,(255,236,198) if i%3!=1 else (255,139,105))
  a.line([pts[3],pts[2]],(64,155,216),.9)
  if i:
   a.poly([(p[0]+nx*r,p[1]+ny*r),(p[0]-nx*r,p[1]-ny*r),(p[0]+dx/n*2,p[1]+dy/n*2)],(58,128,199))
   a.line([(p[0]+nx*r,p[1]+ny*r),(p[0]-nx*r,p[1]-ny*r)],(255,182,127),.65)

def candystroke(a,poly,width=3.9,ornament=False):
 a.line(poly,(124,57,43),width+1)
 a.line(poly,(255,200,66) if ornament else (255,244,207),width)
 if ornament:
  # Gold glass tube with a specular inner filament.
  a.line([(x-.55,y-.35) for x,y in poly],(255,247,184),width*.35)
 else:
  # Cranberry candy bands are genuine short ribbons across the curved tube.
  pts=resample(poly,3.1)
  for i,(x,y) in enumerate(pts):
   if i%2==0 and i+1<len(pts):
    q=pts[i+1];dx=q[0]-x;dy=q[1]-y;n=max(.1,math.hypot(dx,dy));nx=-dy/n;ny=dx/n
    a.line([(x+nx*width*.44,y+ny*width*.44),(x-nx*width*.44+dx/n*.9,y-ny*width*.44+dy/n*.9)],(235,71,86),1.3)
  a.line([(x-.5,y-.2) for x,y in poly],(255,243,200),.6)

def ring(a,theme):
 if theme=='dreamsky':cloudstroke(a,arc(8.5,5.5,2.6,2.6,0,360),1.75)
 elif theme=='living-reef':reefstroke(a,arc(8.5,5.5,2.6,2.6,0,360),1.2,False)
 elif theme=='impossible-fold':foldstroke(a,[(7,2.5),(10,2.5),(12,5.5),(10,8),(7,8),(5.5,5.5),(7,2.5)],1.7)
 else:
  a.ellipse((5.2,2.4,11.8,9),(255,201,71));a.ellipse((7,4.2,10,7.2),(0,0,0));a.rect((7.2,1,9.8,2.8),(255,238,175))

def digit(theme,char,seed):
 a=A(18,36)
 for poly in paths(char,theme):
  if theme=='dreamsky':cloudstroke(a,poly,5.6 if char not in 'CF' else 4.1,seed)
  elif theme=='living-reef':reefstroke(a,poly,2.5,False,seed)
  elif theme=='impossible-fold':foldstroke(a,poly,4.2 if char not in 'CF' else 3.7)
  else:candystroke(a,poly,3.8,char in '0689')
 if theme=='living-reef':reef_forks(a,char)
 if char in 'CF':ring(a,theme)
 if theme=='solstice-workshop' and char.isdigit():
  if char in '0689':
   a.rect((6.2,3,10.8,5.5),(245,180,49));a.arc((7,0.5,10,4),160,370,(255,237,172),.8)
  elif char in '2357':
   cloudstroke(a,[(4,4),(8,3.5),(12.5,4)],1.6)
  if char in '147':
   a.line([(12.5,28),(15.5,33)],(53,168,103),1)
   for y in (29,31,33):a.line([(12.5,y-1),(15,y),(16,y-2)],(109,219,157),.9)
 return a.final()

def sun(a,theme,x,y,r):
 p=THEMES[theme]
 if theme=='dreamsky':
  a.ellipse((x-r,y-r,x+r,y+r),p['sun']);a.ellipse((x-r*.65,y-r*.7,x+r*.45,y+r*.4),p['ink'])
 elif theme=='living-reef':
  for t in np.linspace(0,2*math.pi,10,endpoint=False):
   poly=[(x+(r-.5)*math.cos(t),y+(r-.5)*math.sin(t)),(x+(r+2)*math.cos(t+.12),y+(r+2)*math.sin(t+.12))]
   a.line(poly,p['accent'],1);a.ellipse((poly[-1][0]-.5,poly[-1][1]-.5,poly[-1][0]+.5,poly[-1][1]+.5),p['ink'])
  a.ellipse((x-r,y-r,x+r,y+r),p['blue']);a.ellipse((x-r+1,y-r+1,x+r-1,y+r-1),p['sun'])
 elif theme=='impossible-fold':
  pts=[(x+math.cos(t)*r,y+math.sin(t)*r) for t in np.linspace(0,2*math.pi,9)];a.poly(pts,p['sun']);a.poly([(x,y),(x+r,y),(x+r*.7,y+r*.7),(x,y+r)],p['accent'])
 else:
  a.ellipse((x-r,y-r,x+r,y+r),p['sun']);a.ellipse((x-r*.55,y-r*.65,x-r*.1,y-r*.1),(255,251,210))
  a.rect((x-1.4,y-r-2,x+1.4,y-r),p['ink']);a.arc((x-1,y-r-4,x+1,y-r-1),160,370,p['accent'],.7)

def cloud(a,theme,x,y,w=24,h=10):
 p=THEMES[theme]
 if theme=='dreamsky':
  cloudstroke(a,[(x+w*.17,y+h*.65),(x+w*.32,y+h*.38),(x+w*.5,y+h*.35),(x+w*.7,y+h*.55),(x+w*.83,y+h*.7)],h*.8)
 elif theme=='living-reef':
  # Jellyfish bell: weather clouds become luminous sea creatures.
  a.ellipse((x+2,y,x+w-2,y+h+3),p['accent']);a.rect((x,y+h*.7,x+w,y+h+4),(0,0,0))
  a.arc((x+3,y+1,x+w-3,y+h+2),180,360,p['ink'],1.3)
  a.line([(x+3,y+h*.65),(x+w-3,y+h*.65)],p['blue'],1)
  for k in (5,10,15,20):a.line([(x+k,y+h*.7),(x+k-1,y+h+1),(x+k+1,y+h+3)],p['blue'],.8)
 elif theme=='impossible-fold':
  a.poly([(x,y+h),(x+4,y+3),(x+10,y+3),(x+13,y),(x+18,y+4),(x+w-3,y+4),(x+w,y+h)],p['ink'])
  a.poly([(x,y+h),(x+10,y+3),(x+8,y+h)],p['blue']);a.poly([(x+13,y),(x+18,y+4),(x+15,y+h)],p['accent'])
  a.line([(x+8,y+h),(x+15,y+h),(x+18,y+4)],(255,184,122),.8)
 else:
  # Snow bank on a fir bough.
  for k in range(3):a.poly([(x+k*7+1,y+h),(x+k*7+6,y+2),(x+k*7+12,y+h)],(81,194,134))
  cloudstroke(a,[(x+5,y+3),(x+11,y+2),(x+18,y+4)],3.6)
  a.line([(x+1,y+h),(x+w,y+h)],p['ink'],1)

def weather(theme,i):
 a=A(32,22);p=THEMES[theme]
 if i==0:sun(a,theme,16,11,5)
 elif i in (1,2):sun(a,theme,23,6,3.7);cloud(a,theme,2,7,21 if i==1 else 26,9)
 elif i==3:cloud(a,theme,7,1,23,9);cloud(a,theme,1,8,25,9)
 elif i in (4,5,6):
  cloud(a,theme,3,1,26,9)
  if i==5:
   if theme=='impossible-fold':foldstroke(a,[(18,11),(13,15),(18,15),(13,21)],2.5)
   else:a.poly([(16,11),(11,16),(15,16),(12,21),(22,13),(17,13),(20,10)],p['sun'])
  elif i==6:
   for x,y in ((8,16),(16,19),(24,16)):
    for t in (0,math.pi/3,2*math.pi/3):a.line([(x-2*math.cos(t),y-2*math.sin(t)),(x+2*math.cos(t),y+2*math.sin(t))],p['ink'],.8)
  else:
   for x in (8,16,24):
    if theme=='living-reef':a.ellipse((x-1,15,x+1,18),p['ink']);a.line([(x,13),(x,16)],p['blue'],.7)
    elif theme=='impossible-fold':a.poly([(x,13),(x-3,19),(x,18),(x+2,13)],p['blue'])
    elif theme=='solstice-workshop':a.line([(x,14),(x-2,20)],p['accent'],1.3);a.line([(x-1,17),(x,17)],p['ink'],1)
    else:cloudstroke(a,[(x,14),(x-2,19)],1.5)
 else:
  for y,x1,x2 in ((5,5,26),(10,2,28),(16,5,24)):
   poly=[(x1,y),(x2,y)]
   if theme=='dreamsky':cloudstroke(a,poly,2.4)
   elif theme=='living-reef':a.line([(x1,y),(12,y-1),(20,y+1),(x2,y)],p['blue'],1.5)
   elif theme=='impossible-fold':foldstroke(a,poly,2)
   else:a.line(poly,p['blue'],2);a.line([(x1,y-1),(x2,y-1)],p['ink'],.8)
 return a.final()

def moon(theme,phase,size=14):
 p=THEMES[theme];a=A(size,size);r=size*.39;c=size/2
 yy,xx=np.mgrid[:size*S,:size*S];xx=(xx/S-c)/r;yy=(yy/S-c)/r
 inside=xx*xx+yy*yy<=1;z=np.sqrt(np.maximum(0,1-xx*xx-yy*yy));angle=phase*math.pi/4;lit=(xx*math.sin(angle)-z*math.cos(angle))>0
 arr=np.zeros((size*S,size*S,3),dtype='uint8');arr[inside]=(20,36,49);arr[inside & lit]=p['ink'];a.im=Image.fromarray(arr);a.d=ImageDraw.Draw(a.im)
 if theme=='living-reef':
  a.arc((c-r,c-r,c+r,c+r),190,300,p['accent'],.6)
  a.ellipse((c-r*.5,c-r*.55,c-r*.12,c-r*.17),(210,255,240)) if phase in (3,4,5) else None
 elif theme=='impossible-fold':a.line([(c,1),(c+2,c),(c,size-1)],p['blue'],.7)
 elif theme=='solstice-workshop':a.rect((c-1.2,0.3,c+1.2,2),p['sun'])
 return a.final()

def strip(cells):
 out=Image.new('RGB',(sum(c.width for c in cells),max(c.height for c in cells)));x=0
 for c in cells:out.paste(c,(x,0));x+=c.width
 return out

def styled_line(a,theme,poly,width=2):
 if theme=='dreamsky':cloudstroke(a,poly,width)
 elif theme=='living-reef':reefstroke(a,poly,width,False)
 elif theme=='impossible-fold':foldstroke(a,poly,width)
 else:candystroke(a,poly,width)

def arrow(theme,index):
 a=A(12,14);p=THEMES[theme];dx,dy=[(0,1),(.707,.707),(1,0),(.707,-.707),(0,-1)][index]
 start=(6-dx*4,7-dy*4);end=(6+dx*4,7+dy*4)
 styled_line(a,theme,[start,end],2)
 styled_line(a,theme,[(end[0]-dx*3-dy*2.5,end[1]-dy*3+dx*2.5),end,(end[0]-dx*3+dy*2.5,end[1]-dy*3-dx*2.5)],1.6)
 return a.final()

def supporting(theme):
 p=THEMES[theme];out={}
 a=A(4,4);a.ellipse((.5,.5,3.5,3.5),p['ink']);out['dot']=a.final()
 a=A(20,24);sun(a,theme,5,12,3)
 a.im.paste(moon(theme,6,10).resize((10*S,10*S),Image.Resampling.NEAREST),(10*S,7*S));out['ampm']=a.final()
 a=A(20,24);f=ImageFont.truetype('C:/Windows/Fonts/arialbd.ttf',7*S)
 for x,ch in ((0,'A'),(10,'P')):
  a.d.text((x*S,5*S),ch,font=f,fill=p['ink']);a.d.text((x*S,13*S),'M',font=f,fill=p['blue'])
 out['ampmtext']=a.final()
 a=A(24,24)
 for x,txt in ((0,'mg'),(12,'mm')):a.d.text((x*S,0),txt,font=f,fill=p['ink'])
 a.line([(1,10),(10,10)],p['blue'],.7);a.line([(13,10),(23,10)],p['blue'],.7)
 a.d.text((S,12*S),'dL',font=f,fill=p['ink']);a.d.text((15*S,12*S),'L',font=f,fill=p['ink']);out['units']=a.final()
 a=A(20,20)
 for r in (4,7,10):styled_line(a,theme,arc(10,14,r,r,220,320,10),1.4)
 a.line([(3,3),(17,17)],p['accent'],1.8);out['wifi-off']=a.final()
 a=A(32,32)
 if theme=='dreamsky':
  cloudstroke(a,arc(16,16,8,8,0,360),5.5)
 elif theme=='living-reef':
  for t in np.linspace(0,2*math.pi,12,endpoint=False):
   reefstroke(a,[(16+6*math.cos(t),16+6*math.sin(t)),(16+12*math.cos(t+.1),16+12*math.sin(t+.1))],1.8,False)
  a.ellipse((11,11,21,21),p['accent']);a.ellipse((14,14,18,18),(0,0,0))
 elif theme=='impossible-fold':
  foldstroke(a,[(16+9*math.cos(t),16+9*math.sin(t)) for t in np.linspace(0,2*math.pi,9)],5)
 else:
  a.ellipse((5,5,27,27),(62,151,96));a.ellipse((10,10,22,22),(0,0,0))
  for t in np.linspace(0,2*math.pi,10,endpoint=False):
   x=16+9*math.cos(t);y=16+9*math.sin(t);a.ellipse((x-1,y-1,x+1,y+1),p['accent'])
  a.poly([(15,5),(10,1),(9,7),(16,7),(23,7),(22,1)],p['accent'])
 out['settings']=a.final()
 a=A(32,32)
 for x in (4,15,26):
  for y in (4,15,26):
   if theme=='dreamsky':cloudstroke(a,[(x-1,y),(x+1,y)],3.5)
   elif theme=='living-reef':
    a.line([(x,y+2),(x,y-2)],p['blue'],1.5);a.line([(x-2,y-2),(x,y),(x+2,y-2)],p['ink'],1)
   elif theme=='impossible-fold':
    a.poly([(x-3,y-2),(x+2,y-3),(x+3,y+2),(x-2,y+3)],p['ink']);a.poly([(x-3,y-2),(x+3,y+2),(x-2,y+3)],p['accent'])
   else:
    a.rect((x-3,y-3,x+3,y+3),p['accent']);a.line([(x,y-3),(x,y+3)],p['ink'],1);a.line([(x-3,y),(x+3,y)],p['ink'],1)
 out['grid']=a.final()
 a=A(180,80)
 for x in range(8,180,22):a.line([(x,7),(x,73)],(20,40,48),.5)
 for y in range(10,80,15):a.line([(4,y),(176,y)],(20,40,48),.5)
 styled_line(a,theme,[(5,58),(25,46),(42,49),(60,32),(80,36),(105,25),(128,36),(150,18),(175,23)],2);out['graph']=a.final()
 a=A(56,20)
 for i,col in enumerate([p['accent'],(96,220,112),p['blue'],p['ink']]):
  x=i*14;a.poly([(x+7,1),(x+2,11),(x+3,16),(x+7,18),(x+11,16),(x+12,11)],col)
  if theme=='solstice-workshop':a.rect((x+5,1,x+9,3),p['sun'])
  if theme=='living-reef':a.arc((x+3,8,x+11,17),20,160,p['accent'],1)
  if theme=='impossible-fold':a.poly([(x+7,1),(x+7,18),(x+11,16),(x+12,11)],p['ink'])
  if i<3:a.line([(x+7,7),(x+7,13)],(255,250,230),1);a.line([(x+4,11),(x+7,14),(x+10,11)],(255,250,230),1)
 out['glucose']=a.final();out['snow']=weather(theme,6)
 a=A(32,22)
 for y,length in ((6,20),(11,26),(17,18)):
  styled_line(a,theme,[(3,y),(length,y)]+arc(length,y-2,3,2,90,300,10),1.6)
 out['wind']=a.final()
 return out

def early():
 out=Image.new('RGB',(1510,800),(23,28,34));d=ImageDraw.Draw(out);font=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',20)
 for i,(theme,p) in enumerate(THEMES.items()):
  y=i*200;d.text((15,y+7),p['title'],font=font,fill=p['ink'])
  fs=strip([digit(theme,c,k) for k,c in enumerate('0123456789-CF')]);save(fs,ROOT/theme/'assets'/f'{theme}-font.png')
  out.paste(fs.resize((936,144),Image.Resampling.NEAREST),(15,y+40))
  for j,wi in enumerate((1,4,6)):
   im=weather(theme,wi);out.paste(im.resize((160,110),Image.Resampling.NEAREST),(980+j*170,y+55))
 save(out,ROOT/'construction-preview.png')

def main():
 early()
 # Reuse only the common comparison layout/labels, never the old font masks.
 v1.ROOT=ROOT;v1.THEMES=THEMES;v1.moon=moon
 expected={'font':(234,36),'weather':(256,22),'moon':(112,14),'trend':(60,14),'ampm':(20,24),'ampmtext':(20,24),'dot':(4,4),'units':(24,24),'wifi-off':(20,20),'settings':(32,32),'grid':(32,32),'glucose':(56,20),'graph':(180,80),'snow':(32,22),'wind':(32,22)}
 manifest={'status':'construction-led concept drafts; not deployed','cell_size':[18,36],'display_size':[128,128],'weather_order':['clear','few-clouds','scattered','overcast','rain','thunder','snow','fog'],'themes':{}}
 checks=[]
 for theme,p in THEMES.items():
  assets={'font':strip([digit(theme,c,k) for k,c in enumerate('0123456789-CF')]),
          'weather':strip([weather(theme,i) for i in range(8)]),'moon':strip([moon(theme,i) for i in range(8)]),'trend':strip([arrow(theme,i) for i in range(5)])}
  assets.update(supporting(theme));sizes={}
  for name,im in assets.items():
   assert im.size==expected[name],(theme,name,im.size);sizes[name]=list(im.size)
   for suffix in ('png','jpg'):
    path=ROOT/theme/'assets'/f'{theme}-{name}.{suffix}';save(im,path)
    with Image.open(path) as check:assert check.size==expected[name];check.verify()
    checks.append({'path':str(path.relative_to(ROOT)),'size':list(im.size),'sha256':hashlib.sha256(path.read_bytes()).hexdigest()})
  for kind in ('day','night','weather'):
   im=v1.scene(theme,kind,assets);assert im.size==(128,128)
   save(im,ROOT/theme/'previews'/f'{kind}-128.png');save(im.resize((768,768),Image.Resampling.NEAREST),ROOT/theme/'previews'/f'{kind}-6x.png')
  v1.family_board(theme,assets);manifest['themes'][theme]=sizes
 v1.contact_sheets()
 (ROOT/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
 (ROOT/'validation.json').write_text(json.dumps({'asset_checks':checks,'native_scenes_checked':12,'weather_order':manifest['weather_order']},indent=2)+'\n')
 print('PASS: 4 concept families, 120 decoded PNG/JPEG assets, 12 native 128x128 scenes; fixed atlas sizes.')

if __name__=='__main__':main()
