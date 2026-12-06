"""Four Frixos concept families; deterministic pixel-exact asset/scene renderer.

Design drafts, not deployed assets. Pillow/numpy required. Windows fonts are
used as a starting silhouette for Dreamsky/Tide; no font files redistributed.
"""
from pathlib import Path
import math, json, hashlib, io
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

ROOT=Path(__file__).resolve().parent
S=6
THEMES={
 'waterlight': {'title':'Waterlight','subtitle':'Impressionist reflections','ink':(236,226,208),'sun':(255,211,105),'blue':(130,181,228),'accent':(232,163,174)},
 'dreamsky': {'title':'Dreamsky','subtitle':'Surreal skies and silhouettes','ink':(252,235,190),'sun':(250,205,104),'blue':(68,153,228),'accent':(241,220,169)},
 'orbit': {'title':'Orbit','subtitle':'Geometric colour and rhythm','ink':(253,237,202),'sun':(255,193,58),'blue':(61,173,231),'accent':(255,110,82)},
 'tide-ink': {'title':'Tide & Ink','subtitle':'Woodblock waves and brushwork','ink':(251,233,189),'sun':(251,101,70),'blue':(66,181,198),'accent':(250,103,68)},
}


class Art:
 def __init__(self,w,h,bg=(0,0,0),mode='RGB'):
  self.w=w; self.h=h; self.im=Image.new(mode,(w*S,h*S),bg); self.d=ImageDraw.Draw(self.im)
 def ellipse(self,box,fill,outline=None,width=1): self.d.ellipse(tuple(round(v*S) for v in box),fill=fill,outline=outline,width=round(width*S))
 def rect(self,box,fill): self.d.rectangle(tuple(round(v*S) for v in box),fill=fill)
 def poly(self,pts,fill): self.d.polygon([(round(x*S),round(y*S)) for x,y in pts],fill=fill)
 def line(self,pts,fill,width=1,round=False):
  self.d.line([(int(x*S),int(y*S)) for x,y in pts],fill=fill,width=max(1,int(width*S)),joint='curve')
  if round:
   for x,y in (pts[0],pts[-1]): self.ellipse((x-width/2,y-width/2,x+width/2,y+width/2),fill)
 def arc(self,box,start,end,fill,width=1): self.d.arc(tuple(round(v*S) for v in box),start,end,fill=fill,width=round(width*S))
 def finish(self): return self.im.resize((self.w,self.h),Image.Resampling.LANCZOS)


def save(im,path):
 path.parent.mkdir(parents=True,exist_ok=True)
 b=io.BytesIO(); im.save(b,format='JPEG' if path.suffix=='.jpg' else 'PNG',**({'quality':100,'subsampling':0} if path.suffix=='.jpg' else {}))
 temp=path.with_suffix(path.suffix+'.tmp'); temp.write_bytes(b.getvalue()); temp.replace(path)


def glyph_mask(theme,char):
 a=Art(18,36,0,'L')
 if char=='-':
  a.line([(3,18),(14,18)],255,3 if theme!='tide-ink' else 2.5,True)
 elif char in ('C','F'):
  a.ellipse((5,2,12,9),255); a.ellipse((7,4,10,7),0)
  if char=='C':
   pts=[(9+5.2*math.cos(t),23+9*math.sin(t)) for t in np.linspace(math.radians(-50),math.radians(-310),80)]
   a.line(pts,255,3.0,True)
  else:
   a.line([(4,32),(4,14),(14,14)],255,3)
   a.line([(4,23),(12,23)],255,3)
 elif theme in ('dreamsky','tide-ink'):
  fname='georgiab.ttf' if theme=='dreamsky' else 'georgiaz.ttf'
  font=ImageFont.truetype('C:/Windows/Fonts/'+fname,36*S)
  box=font.getbbox(char); t=Image.new('L',(box[2]-box[0]+4*S,box[3]-box[1]+4*S))
  ImageDraw.Draw(t).text((2*S-box[0],2*S-box[1]),char,font=font,fill=255)
  t=t.crop(t.getbbox()).resize((15*S,32*S),Image.Resampling.LANCZOS)
  a.im.paste(t,(1*S,2*S))
 else:
  # Custom geometric/rounded numeral skeletons, rather than recoloured originals.
  roundish=theme=='waterlight'; w=3.8 if roundish else 3.4
  if char=='0':
   if roundish: a.ellipse((2,2,16,34),255); a.ellipse((6,6,12,30),0)
   else:
    a.line([(6,3),(12,3),(15,7),(15,29),(12,33),(6,33),(3,29),(3,7),(6,3)],255,w)
  elif char=='1': a.line([(3,8),(9,3),(9,33)],255,w,roundish); a.line([(4,33),(14,33)],255,w)
  elif char=='2':
   a.line([(3,8),(5,4),(12,3),(15,7),(15,12),(3,30),(3,33),(15,33)],255,w,roundish)
  elif char=='3': a.line([(3,4),(13,3),(15,8),(14,14),(9,18),(14,20),(15,27),(13,32),(3,33)],255,w,roundish)
  elif char=='4': a.line([(12,33),(12,3),(3,23),(16,23)],255,w,roundish)
  elif char=='5': a.line([(15,3),(4,3),(3,17),(11,16),(15,20),(15,28),(12,33),(3,32)],255,w,roundish)
  elif char=='6':
   a.line([(14,4),(9,3),(4,9),(3,19),(3,28),(6,33),(12,33),(15,29),(15,22),(11,18),(4,19)],255,w,roundish)
  elif char=='7': a.line([(3,3),(15,3),(6,33)],255,w,roundish)
  elif char=='8':
   if roundish:
    a.ellipse((2.5,2,15.5,18.5),255);a.ellipse((6,5,12,15),0)
    a.ellipse((2,17,16,34),255);a.ellipse((6,20,12,31),0)
   else:
    a.line([(6,3),(12,3),(15,7),(14,13),(9,18),(4,13),(3,7),(6,3)],255,w)
    a.line([(9,18),(14,22),(15,29),(12,33),(6,33),(3,29),(4,22),(9,18)],255,w)
  elif char=='9':
   a.line([(14,18),(7,19),(3,15),(3,7),(6,3),(12,3),(15,8),(15,24),(11,31),(5,33)],255,w,roundish)
 return a.im


def paint(theme,mask,seed=0):
 w,h=mask.size; x=np.linspace(0,1,w)[None,:,None];y=np.linspace(0,1,h)[:,None,None]
 p=THEMES[theme]
 if theme=='waterlight':
  top=np.array([218,201,236]);bot=np.array([255,211,164]); arr=np.broadcast_to(top*(1-y)+bot*y,(h,w,3)).copy()
  texture=Image.fromarray(arr.astype('uint8')); d=ImageDraw.Draw(texture)
  for j in range(7):
   cy=(j+.4)*h/7; cx=(math.sin(j*2+seed)*.35+.5)*w
   colors=[(153,191,229),(248,220,178),(211,174,214),(169,215,209)]
   d.ellipse((cx-w*.65,cy-h*.08,cx+w*.65,cy+h*.11),fill=colors[(j+seed)%4])
  texture=texture.filter(ImageFilter.GaussianBlur(S*.5))
 elif theme=='dreamsky':
  top=np.array([38,105,195]);bot=np.array([112,193,244]); arr=np.broadcast_to(top*(1-y)+bot*y,(h,w,3)).copy()
  texture=Image.fromarray(arr.astype('uint8'));d=ImageDraw.Draw(texture)
  for cy,cx in [(h*.3,w*.55),(h*.72,w*.23)]:
   for ox,oy,sz in [(-.14,0,.15),(0,-.05,.2),(.18,.01,.14)]:
    d.ellipse((cx+ox*w-sz*w,cy+oy*h-sz*w,cx+ox*w+sz*w,cy+oy*h+sz*w),fill=(250,238,208))
  edge=ImageChops.subtract(mask,mask.filter(ImageFilter.MinFilter(7)))
  texture=Image.composite(Image.new('RGB',(w,h),p['ink']),texture,edge)
 elif theme=='orbit':
  texture=Image.new('RGB',(w,h),p['ink']);d=ImageDraw.Draw(texture)
  d.rectangle((0,h*.55,w,h*.76),fill=p['accent'])
  d.ellipse((-w*.6,-h*.12,w*.7,h*.4),fill=p['sun'])
  d.rectangle((w*.55,h*.75,w,h),fill=p['blue'])
 else:
  texture=Image.new('RGB',(w,h),p['ink']);d=ImageDraw.Draw(texture)
  for j in range(3):
   yy=h*(.55+j*.17)
   d.arc((-w*.7,yy-h*.14,w*1.3,yy+h*.13),185,355,fill=(46,137,166),width=max(1,int(S*.85)))
  d.rectangle((0,h*.22,w*.5,h*.29),fill=p['accent'])
 result=Image.composite(texture,Image.new('RGB',(w,h)),mask)
 return result.resize((w//S,h//S),Image.Resampling.LANCZOS)


def font_sheet(theme):
 out=Image.new('RGB',(234,36))
 for i,ch in enumerate('0123456789-CF'):
  out.paste(paint(theme,glyph_mask(theme,ch),i),(i*18,0))
 return out


def sun(a,theme,x,y,r):
 p=THEMES[theme]
 if theme=='waterlight':
  a.ellipse((x-r-1,y-r-1,x+r+1,y+r+1),(187,147,124))
  a.ellipse((x-r,y-r,x+r,y+r),p['sun']);a.ellipse((x-r*.6,y-r*.6,x+r*.4,y+r*.4),(255,235,167))
 elif theme=='dreamsky':
  a.ellipse((x-r,y-r,x+r,y+r),p['sun']); a.line([(x-r-1,y+r+2),(x+r+1,y+r+2)],p['ink'],1)
 elif theme=='orbit':
  a.ellipse((x-r,y-r,x+r,y+r),p['sun'])
  for ang in np.linspace(0,2*math.pi,8,endpoint=False):
   a.line([(x+(r+2)*math.cos(ang),y+(r+2)*math.sin(ang)),(x+(r+3.5)*math.cos(ang),y+(r+3.5)*math.sin(ang))],p['accent'],1)
 else:
  a.ellipse((x-r,y-r,x+r,y+r),p['sun'])
  a.line([(x-r,y+r*.45),(x+r,y+r*.45)],p['ink'],.7)


def cloud(a,theme,x,y,w=23,h=10):
 p=THEMES[theme]
 if theme=='orbit':
  for cx,cy,r in [(x+w*.25,y+h*.55,h*.42),(x+w*.5,y+h*.36,h*.55),(x+w*.76,y+h*.6,h*.38)]: a.ellipse((cx-r,cy-r,cx+r,cy+r),p['ink'])
  a.rect((x+w*.12,y+h*.6,x+w*.9,y+h),p['blue'])
 elif theme=='tide-ink':
  a.line([(x+1,y+h),(x+w-1,y+h)],p['blue'],2)
  for cx,cy,r in [(x+w*.23,y+h*.6,h*.35),(x+w*.48,y+h*.38,h*.53),(x+w*.76,y+h*.61,h*.36)]:
   a.ellipse((cx-r,cy-r,cx+r,cy+r),p['ink']);a.arc((cx-r+1,cy-r+1,cx+r-1,cy+r-1),190,345,p['blue'],1)
 else:
  cols=[p['ink'],p['ink'],p['ink']] if theme=='dreamsky' else [(181,194,226),(230,213,230),(248,222,197)]
  for (cx,cy,r),c in zip([(x+w*.23,y+h*.6,h*.42),(x+w*.48,y+h*.35,h*.56),(x+w*.75,y+h*.6,h*.43)],cols): a.ellipse((cx-r,cy-r,cx+r,cy+r),c)
  a.rect((x+w*.13,y+h*.6,x+w*.88,y+h),cols[1])
  if theme=='dreamsky': a.line([(x+w*.2,y+h+.5),(x+w*.8,y+h+.5)],p['blue'],1)


def weather(theme,index):
 a=Art(32,22);p=THEMES[theme]
 if index==0: sun(a,theme,16,11,6)
 elif index==1:
  sun(a,theme,20,7,4.5);cloud(a,theme,3,10,20,8)
 elif index==2:
  sun(a,theme,22,7,4);cloud(a,theme,3,7,24,10)
 elif index==3:
  cloud(a,theme,8,3,22,10);cloud(a,theme,1,9,24,10)
 elif index in (4,5,6):
  cloud(a,theme,3,2,26,10)
  if index==5: a.poly([(16,10),(11,16),(15,16),(12,21),(22,13),(17,13),(20,10)],p['sun'])
  elif index==6:
   for x,y in ((8,16),(16,18),(24,15)):
    for angle in (0,math.pi/3,2*math.pi/3):
     a.line([(x-2*math.cos(angle),y-2*math.sin(angle)),(x+2*math.cos(angle),y+2*math.sin(angle))],p['ink'],.8)
  else:
   for x in (8,15,23):
    a.line([(x,14),(x-2,18 if index==4 else 21)],p['blue'],1.3 if index==4 else 2)
 else:
  for yy,x1,x2 in [(5,5,27),(10,2,25),(15,6,29),(19,3,22)]: a.line([(x1,yy),(x2,yy)],p['blue'] if yy%2 else p['ink'],1.5)
 return a.finish()


def moon(theme,phase,size=14):
 a=Art(size,size);p=THEMES[theme];r=size*.41;c=size/2
 # Full sphere illumination; phase 0=new, 4=full, waxing right then waning left.
 yy,xx=np.mgrid[:size*S,:size*S];xx=(xx/S-c)/r;yy=(yy/S-c)/r
 inside=xx*xx+yy*yy<=1; z=np.sqrt(np.maximum(0,1-xx*xx-yy*yy))
 angle=phase*math.pi/4
 lit=(xx*math.sin(angle)-z*math.cos(angle))>0
 arr=np.zeros((size*S,size*S,3),dtype='uint8');arr[inside]=(22,37,54);arr[inside & lit]=p['ink']
 a.im=Image.fromarray(arr);a.d=ImageDraw.Draw(a.im)
 if theme=='tide-ink': a.arc((c-r,c-r,c+r,c+r),65,140,p['blue'],.8)
 if theme=='orbit': a.ellipse((size-2.2,1,size-.8,2.4),p['accent'])
 return a.finish()


def sheet(cells):
 out=Image.new('RGB',(sum(i.width for i in cells),max(i.height for i in cells)));x=0
 for im in cells:out.paste(im,(x,0));x+=im.width
 return out


def arrow(theme,index):
 a=Art(12,14);p=THEMES[theme]
 vectors=[(0,1),(.707,.707),(1,0),(.707,-.707),(0,-1)]
 dx,dy=vectors[index];start=(6-dx*4,7-dy*4);end=(6+dx*4,7+dy*4)
 if theme=='tide-ink':
  a.poly([(start[0]-dy*.7,start[1]+dx*.7),(end[0]-dy*1.7,end[1]+dx*1.7),(end[0]+dy*1.7,end[1]-dx*1.7),(start[0]+dy*.7,start[1]-dx*.7)],p['blue'])
  a.line([(end[0]-dx*3-dy*3,end[1]-dy*3+dx*3),end,(end[0]-dx*3+dy*3,end[1]-dy*3-dx*3)],p['accent'],1.7)
 else:
  a.line([start,end],p['blue'] if theme=='dreamsky' else p['ink'],2,theme=='waterlight')
  a.line([(end[0]-dx*3-dy*3,end[1]-dy*3+dx*3),end,(end[0]-dx*3+dy*3,end[1]-dy*3-dx*3)],p['accent'],2,theme=='waterlight')
 return a.finish()


def ampm(theme,text=False):
 a=Art(20,24);p=THEMES[theme]
 if text:
  f=ImageFont.truetype('C:/Windows/Fonts/arialbd.ttf',7*S)
  a.d.text((0,7*S),'A',font=f,fill=p['ink']);a.d.text((10*S,7*S),'P',font=f,fill=p['ink'])
  a.d.text((0,14*S),'M',font=f,fill=p['ink']);a.d.text((10*S,14*S),'M',font=f,fill=p['ink'])
 else:
  sun(a,theme,5,12,3)
  m=moon(theme,6,10).resize((10*S,10*S),Image.Resampling.NEAREST);a.im.paste(m,(10*S,7*S))
 return a.finish()


def other_assets(theme):
 p=THEMES[theme];out={}
 a=Art(4,4);a.ellipse((.5,.5,3.5,3.5),p['ink']);out['dot']=a.finish()
 out['ampm']=ampm(theme);out['ampmtext']=ampm(theme,True)
 a=Art(24,24);f=ImageFont.truetype('C:/Windows/Fonts/arialbd.ttf',7*S)
 a.d.text((0,0),'mg',font=f,fill=p['ink']);a.d.text((12*S,0),'mm',font=f,fill=p['ink'])
 a.line([(1,10),(10,10)],p['ink'],.7);a.line([(13,10),(23,10)],p['ink'],.7)
 a.d.text((1*S,12*S),'dL',font=f,fill=p['ink']);a.d.text((15*S,12*S),'L',font=f,fill=p['ink']);out['units']=a.finish()
 a=Art(20,20)
 for r in (4,7,10): a.arc((10-r,14-r,10+r,14+r),220,320,p['blue'],1.5)
 a.line([(3,3),(17,17)],p['accent'],2);out['wifi-off']=a.finish()
 a=Art(32,32)
 for t in np.linspace(0,2*math.pi,8,endpoint=False): a.line([(16+7*math.cos(t),16+7*math.sin(t)),(16+12*math.cos(t),16+12*math.sin(t))],p['blue'] if theme=='tide-ink' else p['ink'],4,theme=='waterlight')
 a.ellipse((7,7,25,25),p['blue'] if theme=='dreamsky' else p['ink'])
 if theme=='tide-ink':
  a.arc((10,10,22,22),10,330,p['blue'],2);a.ellipse((14,14,19,19),p['accent'])
 elif theme=='orbit': a.rect((12,12,20,20),p['accent'])
 else: a.ellipse((12,12,20,20),p['blue'] if theme=='waterlight' else p['ink'])
 out['settings']=a.finish()
 a=Art(32,32)
 for x in (3,14,25):
  for y in (3,14,25):
   col=p['blue'] if theme=='tide-ink' else p['ink']
   if theme=='waterlight': a.ellipse((x,y,x+4,y+4),[p['ink'],p['accent'],p['blue']][(x//11+y//11)%3])
   elif theme=='dreamsky':
    a.rect((x,y,x+5,y+5),p['ink']);a.rect((x+1,y+1,x+4,y+4),p['blue'])
   else:a.rect((x,y,x+4,y+4),col if theme!='orbit' else [p['ink'],p['accent'],p['sun']][(x//11+y//11)%3])
 out['grid']=a.finish()
 a=Art(180,80)
 for x in range(8,180,22):a.line([(x,7),(x,73)],(24,45,60),.5)
 for y in range(10,80,15):a.line([(4,y),(176,y)],(24,45,60),.5)
 a.line([(5,58),(25,46),(42,49),(60,32),(80,36),(105,25),(128,36),(150,18),(175,23)],p['blue'],2);out['graph']=a.finish()
 a=Art(56,20)
 for i,col in enumerate([p['accent'],(96,220,112),p['blue'],p['ink']]):
  x=i*14;a.poly([(x+7,1),(x+2,11),(x+3,16),(x+7,18),(x+11,16),(x+12,11)],col)
  if i<3:a.line([(x+7,7),(x+7,13)],(255,250,230),1);a.line([(x+4,11),(x+7,14),(x+10,11)],(255,250,230),1)
 out['glucose']=a.finish()
 a=Art(32,22);cloud(a,theme,3,1,26,10)
 for x,y in ((8,16),(16,18),(24,15)):
  for angle in (0,math.pi/3,2*math.pi/3):
   a.line([(x-2*math.cos(angle),y-2*math.sin(angle)),(x+2*math.cos(angle),y+2*math.sin(angle))],p['ink'],.8)
 out['snow']=a.finish()
 a=Art(32,22)
 for y,length in ((6,20),(11,26),(17,18)):
  a.line([(3,y),(length,y)],p['blue'],1.5)
  a.arc((length-4,y-4,length+3,y),190,360,p['ink'],1.3)
 out['wind']=a.finish()
 return out


def small_text(im,xy,text,color,size=8):
 # Same auxiliary type in all comparisons: keeps focus on digits and icons.
 f=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',size)
 ImageDraw.Draw(im).text(xy,text,font=f,fill=color)


def number(im,atlas,text,x,y):
 for ch in text:
  if ch==':':
   ImageDraw.Draw(im).ellipse((x+1,y+12,x+4,y+15),fill=(244,225,184));ImageDraw.Draw(im).ellipse((x+1,y+23,x+4,y+26),fill=(244,225,184));x+=7
  else:
   i=int(ch) if ch.isdigit() else {'-':10,'C':11,'F':12}[ch]
   im.paste(atlas.crop((i*18,0,i*18+18,36)),(x,y));x+=18


def scene(theme,kind,assets):
 im=Image.new('RGB',(128,128));p=THEMES[theme]
 cfg={'day':('10:23',1,5,'18C','GOOD MORNING','HUM 64%  WIND 8'),
      'night':('2:20',0,6,'-8C','SLEEP WELL','CLEAR  SUN 07:12'),
      'weather':('07:45',4,3,'12C','RAIN EXPECTED','HUM 81%  WIND 14')}[kind]
 time,wi,mi,temp,title,footer=cfg
 if kind=='night':
  im.paste(moon(theme,7,22),(19,3))
 else:
  im.paste(assets['weather'].crop((wi*32,0,wi*32+32,22)),(14,3))
 im.paste(assets['moon'].crop((mi*14,0,mi*14+14,14)),(99,7))
 number(im,assets['font'],time,(128-(len(time)-1)*18-7)//2,30)
 number(im,assets['font'],temp,(128-len(temp)*18)//2,78)
 small_text(im,(max(0,(128-len(title)*4)//2),67),title,p['ink'],7)
 small_text(im,(max(1,(128-len(footer)*4)//2),118),footer,p['blue'],7)
 return im


def contact_sheets():
 font=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',20)
 sub=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',13)
 for kind in ('day','night','weather'):
  out=Image.new('RGB',(1664,510),(25,29,34));d=ImageDraw.Draw(out)
  d.text((18,12),f'FRIXOS / {kind.upper()} — identical 128 × 128 layouts, enlarged 3×',font=font,fill=(239,235,220))
  d.text((18,42),'Concept artwork only — not photographs or calibrated optical simulations',font=sub,fill=(165,177,188))
  for i,(name,p) in enumerate(THEMES.items()):
   x=16+i*416;d.text((x,80),p['title'],font=font,fill=p['ink'])
   im=Image.open(ROOT/name/'previews'/f'{kind}-128.png')
   out.paste(im.resize((384,384),Image.Resampling.NEAREST),(x,112))
  save(out,ROOT/f'compare-{kind}.png')
 # Overview all 12 scenes, 4 columns × 3 rows.
 out=Image.new('RGB',(1192,1000),(25,29,34));d=ImageDraw.Draw(out)
 d.text((20,15),'FRIXOS / FOUR NEW VISUAL WORLDS',font=font,fill=(240,235,220))
 for i,(name,p) in enumerate(THEMES.items()):
  x=20+i*294;d.text((x,60),p['title'],font=font,fill=p['ink'])
  for j,kind in enumerate(('day','night','weather')):
   y=100+j*295;d.text((x,y),kind.upper(),font=sub,fill=(165,177,188))
   im=Image.open(ROOT/name/'previews'/f'{kind}-128.png');out.paste(im.resize((256,256),Image.Resampling.NEAREST),(x,y+22))
 save(out,ROOT/'overview.png')


def family_board(theme,assets):
 p=THEMES[theme];out=Image.new('RGB',(1020,730),(25,29,34));d=ImageDraw.Draw(out)
 f=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',22);s=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',14)
 d.text((24,18),p['title']+' / '+p['subtitle'],font=f,fill=p['ink'])
 d.text((24,55),'DIGITS + MINUS + CELSIUS / FAHRENHEIT  •  18 × 36 CELLS',font=s,fill=(168,179,188))
 out.paste(assets['font'].resize((936,144),Image.Resampling.NEAREST),(24,82))
 d.text((24,244),'CLEAR / FEW CLOUDS / SCATTERED / OVERCAST / RAIN / THUNDER / SNOW / FOG',font=s,fill=(168,179,188))
 out.paste(assets['weather'].resize((768,66),Image.Resampling.NEAREST),(24,273))
 d.text((24,365),'MOON PHASES',font=s,fill=(168,179,188));out.paste(assets['moon'].resize((336,42),Image.Resampling.NEAREST),(24,393))
 d.text((410,365),'TRENDS',font=s,fill=(168,179,188));out.paste(assets['trend'].resize((180,42),Image.Resampling.NEAREST),(410,393))
 d.text((650,365),'AM / PM',font=s,fill=(168,179,188));out.paste(assets['ampm'].resize((60,72),Image.Resampling.NEAREST),(650,393))
 d.text((24,481),'STATUS / UNITS / GLUCOSE / SETTINGS / GRID',font=s,fill=(168,179,188))
 x=24
 for k in ('wifi-off','units','glucose','settings','grid'):
  im=assets[k];out.paste(im.resize((im.width*3,im.height*3),Image.Resampling.NEAREST),(x,510));x+=im.width*3+25
 d.text((24,630),'EXTRA WEATHER: SNOW / WIND',font=s,fill=(168,179,188))
 for x,k in ((24,'snow'),(140,'wind')):
  im=assets[k];out.paste(im.resize((96,66),Image.Resampling.NEAREST),(x,656))
 save(out,ROOT/theme/'family-board.png')


def main():
 manifest={'status':'concept drafts; not deployed','cell_size':[18,36],'display_size':[128,128], 'themes':{}}
 for theme,p in THEMES.items():
  assets={'font':font_sheet(theme),'weather':sheet([weather(theme,i) for i in range(8)]),
          'moon':sheet([moon(theme,i) for i in range(8)]),'trend':sheet([arrow(theme,i) for i in range(5)])}
  assets.update(other_assets(theme))
  rows={}
  for kind,im in assets.items():
   save(im,ROOT/theme/'assets'/f'{theme}-{kind}.png')
   save(im,ROOT/theme/'assets'/f'{theme}-{kind}.jpg')
   rows[kind]=list(im.size)
  assert assets['font'].size==(234,36);assert assets['weather'].size==(256,22)
  for kind in ('day','night','weather'):
   im=scene(theme,kind,assets);assert im.size==(128,128)
   save(im,ROOT/theme/'previews'/f'{kind}-128.png')
   save(im.resize((768,768),Image.Resampling.NEAREST),ROOT/theme/'previews'/f'{kind}-6x.png')
  family_board(theme,assets);manifest['themes'][theme]=rows
 contact_sheets()
 (ROOT/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
 expected={'font':(234,36),'weather':(256,22),'moon':(112,14),'trend':(60,14),
           'ampm':(20,24),'ampmtext':(20,24),'dot':(4,4),'units':(24,24),
           'wifi-off':(20,20),'settings':(32,32),'grid':(32,32),'glucose':(56,20),
           'graph':(180,80),'snow':(32,22),'wind':(32,22)}
 checks=[]
 for theme,kinds in manifest['themes'].items():
  for kind,size in kinds.items():
   assert tuple(size)==expected[kind]
   for suffix in ('png','jpg'):
    path=ROOT/theme/'assets'/f'{theme}-{kind}.{suffix}'
    with Image.open(path) as im:
     assert im.size==expected[kind];im.verify()
    checks.append({'path':str(path.relative_to(ROOT)),'size':size,'sha256':hashlib.sha256(path.read_bytes()).hexdigest()})
  for kind in ('day','night','weather'):
   with Image.open(ROOT/theme/'previews'/f'{kind}-128.png') as im:
    assert im.size==(128,128);im.verify()
 (ROOT/'validation.json').write_text(json.dumps({'asset_checks':checks,'native_scenes_checked':12,
  'weather_order':['clear','few-clouds','scattered','overcast','rain','thunder','snow','fog']},indent=2)+'\n')
 print('Rendered four concept families, 15 asset types per family, 12 matched 128x128 scenes.')
 print('PASS: 120 PNG/JPEG asset files and 12 native scenes decoded with exact expected geometry.')


if __name__=='__main__': main()
