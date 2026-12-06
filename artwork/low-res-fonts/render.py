"""Draw six Frixos concepts directly into isolated 18x36 cells."""
from pathlib import Path
import importlib.util, math, json, hashlib
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter, ImageChops

ROOT=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('geometry',ROOT.parent/'font-concepts-v2'/'render_concepts.py')
geo=importlib.util.module_from_spec(spec);spec.loader.exec_module(geo)
S=4
STYLES=['split-flap','alien-archaeology','liquid-metal','paper-cut','neon-diner','tiny-machines']
CHARS='0123456789-CF'

def mask(char, angular=False, width=3.5):
 im=Image.new('L',(18*S,36*S));d=ImageDraw.Draw(im)
 ps=geo.paths(char,'impossible-fold' if angular else 'round')
 for p in ps:
  d.line([(round(x*S),round(y*S)) for x,y in p],fill=255,width=round(width*S),joint='curve')
  if not angular:
   for x,y in (p[0],p[-1]):
    r=width*S/2;d.ellipse((x*S-r,y*S-r,x*S+r,y*S+r),fill=255)
 if char in 'CF':
  d.ellipse((5*S,2*S,12*S,9*S),fill=255)
  d.ellipse((7*S,4*S,10*S,7*S),fill=0)
 return im

def textured(char,style):
 angular=style in ('alien-archaeology','paper-cut','tiny-machines')
 widths={'split-flap':3.7,'alien-archaeology':4.6,'liquid-metal':4.4,'paper-cut':4.6,'neon-diner':2.2,'tiny-machines':4.0}
 m=mask(char,angular,widths[style]); a=np.asarray(m,dtype=float)/255
 yy,xx=np.mgrid[0:36*S,0:18*S]; x=xx/S;y=yy/S
 if style=='split-flap':
  bg=Image.new('RGB',m.size,(24,27,30));d=ImageDraw.Draw(bg)
  d.rounded_rectangle((S,1*S,17*S,35*S),radius=1*S,fill=(32,35,38),outline=(82,86,84),width=S//2)
  d.line((1*S,18*S,17*S,18*S),fill=(6,7,8),width=S)
  d.rectangle((0,16*S,1*S,20*S),fill=(100,100,94));d.rectangle((17*S,16*S,18*S,20*S),fill=(100,100,94))
  fill=Image.new('RGB',m.size,(244,226,186)); bg.paste(fill,(0,0),m)
  d=ImageDraw.Draw(bg); d.line((1*S,18*S,17*S,18*S),fill=(61,57,47),width=S//3)
  return bg
 if style=='alien-archaeology':
  base=np.zeros((36*S,18*S,3));v=((x.astype(int)*11+y.astype(int)*7)%19)
  for i,c in enumerate((207,160,95)):base[:,:,i]=c+v
  col=Image.fromarray(np.uint8(np.clip(base,0,255)));d=ImageDraw.Draw(col)
  for y0 in (7,15,24,30):
   for x0 in (4,10,15):
    if m.getpixel((x0*S,y0*S))>200:
     d.polygon([(x0*S,(y0-1)*S),((x0+1.5)*S,y0*S),(x0*S,(y0+1)*S)],fill=(31,143,136))
  return Image.composite(col,Image.new('RGB',m.size),m)
 if style=='paper-cut':
  bg=Image.new('RGB',m.size);shift=ImageChops.offset(m,1*S,1*S);bg.paste((124,43,100),(0,0),shift)
  shift=ImageChops.offset(m,-S//2,S//2);bg.paste((29,155,150),(0,0),shift)
  fill=Image.new('RGB',m.size,(255,222,163));d=ImageDraw.Draw(fill)
  d.polygon([(0,20*S),(18*S,11*S),(18*S,21*S),(0,31*S)],fill=(240,111,82))
  bg.paste(fill,(0,0),m);return bg
 if style=='liquid-metal':
  # Broad reflective bands rather than photographic microdetail.
  v=np.clip(155+61*np.sin(y*.32+x*.24)+39*np.cos(x*.52-y*.12),75,255)
  rgb=np.stack((v*.88,v*.95,np.clip(v*1.04,0,255)),2)*a[:,:,None]
  return Image.fromarray(np.uint8(np.clip(rgb,0,255)))
 if style=='neon-diner':
  core=np.asarray(mask(char,False,1.05),dtype=float)/255
  blur=np.asarray(mask(char,False,2.4).filter(ImageFilter.GaussianBlur(S*1.1)),dtype=float)/255
  tone=(255,32,158) if CHARS.index(char)%2==0 else (35,220,255)
  rgb=np.zeros((36*S,18*S,3))
  for i,c in enumerate(tone):rgb[:,:,i]=np.clip(blur*c*.8+core*(130+c*.5),0,255)
  return Image.fromarray(rgb.astype('uint8'))
 # Machines: strong brass/steel skeleton with large rivets and gear at a terminal.
 bg=Image.new('RGB',m.size);rim=m.filter(ImageFilter.MaxFilter(S+1));bg.paste((115,65,28),(0,0),rim)
 fill=Image.new('RGB',m.size,(211,159,89));d=ImageDraw.Draw(fill)
 d.line((0,10*S,18*S,10*S),fill=(255,222,151),width=S)
 d.line((0,24*S,18*S,24*S),fill=(85,105,110),width=2*S)
 bg.paste(fill,(0,0),m);d=ImageDraw.Draw(bg)
 for y0 in (10,24):
  for x0 in (4,13):
   if m.getpixel((x0*S,y0*S))>220:
    d.ellipse(((x0-.8)*S,(y0-.8)*S,(x0+.8)*S,(y0+.8)*S),fill=(255,222,137))
 if char in '03689':
  # A prominent large cog, positioned in the lower counter. It stays inside
  # the cell and keeps a dark centre so the counter is not filled.
  x0,y0=8.5,25
  for k in range(8):
   t=k*math.pi/4;dx,dy=math.cos(t),math.sin(t)
   d.line(((x0+1.2*dx)*S,(y0+1.2*dy)*S,(x0+2*dx)*S,(y0+2*dy)*S),fill=(222,156,69),width=S//2)
  d.ellipse(((x0-1.4)*S,(y0-1.4)*S,(x0+1.4)*S,(y0+1.4)*S),fill=(224,164,78))
  d.ellipse(((x0-.7)*S,(y0-.7)*S,(x0+.7)*S,(y0+.7)*S),fill=(25,29,32))
 return bg

def cell(char,style):
 im=textured(char,style).resize((18,36),Image.Resampling.LANCZOS)
 return im

def main():
 ROOT.mkdir(exist_ok=True);data={}; strips={}
 for style in STYLES:
  strip=Image.new('RGB',(234,36))
  for i,ch in enumerate(CHARS):strip.paste(cell(ch,style),(i*18,0))
  png=ROOT/(style+'-font.png');jpg=ROOT/(style+'-font.jpg')
  strip.save(png);strip.save(jpg,quality=100,subsampling=0)
  strips[style]=Image.open(jpg).convert('RGB')
  assert strips[style].size==(234,36)
  data[style]={'size':[234,36],'cell':[18,36],'sha256':hashlib.sha256(jpg.read_bytes()).hexdigest()}
 f=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',19);small=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',14)
 board=Image.new('RGB',(1450,6*181+45),(22,26,32));d=ImageDraw.Draw(board)
 d.text((16,10),'13 GLYPHS — 0–9, MINUS, °C, °F  |  5× ENLARGEMENT',font=f,fill='white')
 scenes=Image.new('RGB',(1050,6*160+45),(22,26,32));ds=ImageDraw.Draw(scenes)
 ds.text((16,10),'MATCHED TEMPERATURE READINGS — 4× ENLARGEMENT',font=f,fill='white')
 for row,style in enumerate(STYLES):
  y=45+row*181;d.text((15,y),style,font=f,fill='white')
  board.paste(strips[style].resize((1170,180),Image.Resampling.NEAREST),(260,y))
  y=45+row*160;ds.text((15,y),style,font=f,fill='white')
  for x,ids in [(260,[10,8,11]),(570,[10,1,2,12])]:
   sample=Image.new('RGB',(18*len(ids),36))
   for j,i in enumerate(ids):sample.paste(strips[style].crop((18*i,0,18*i+18,36)),(j*18,0))
   scenes.paste(sample.resize((sample.width*4,144),Image.Resampling.NEAREST),(x,y))
 board.save(ROOT/'glyph-comparison.png');scenes.save(ROOT/'temperature-comparison.png')
 (ROOT/'validation.json').write_text(json.dumps(data,indent=2))
 print('Saved six 234x36 JPEG/PNG strips with 13 isolated cells each.')
if __name__=='__main__':main()
