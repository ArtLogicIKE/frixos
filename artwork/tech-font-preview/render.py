from pathlib import Path
import math
from PIL import Image, ImageDraw, ImageFont, ImageFilter

ROOT=Path(__file__).resolve().parent
S=6
paths={
 '1':[[(4,9),(9,4),(9,31)],[(4,31),(14,31)]],
 '0':[[(6,4),(12,4),(14,7),(14,28),(12,31),(6,31),(4,28),(4,7),(6,4)]],
 '2':[[(4,8),(6,4),(12,4),(14,8),(14,12),(4,28),(4,31),(14,31)]],
 '3':[[(4,5),(12,5),(14,8),(14,13),(11,17),(7,17)],[(11,17),(14,20),(14,27),(12,31),(4,31)]]}
styles=['Vector Terminal','Circuit Trace','Blueprint','Hologram','Modular Robotics','Data Constellation']

def render(ch,style):
 im=Image.new('RGB',(18*S,36*S)); d=ImageDraw.Draw(im)
 def line(p,c,w): d.line([(int(x*S),int(y*S)) for x,y in p],fill=c,width=int(w*S),joint='curve')
 def dot(x,y,r,c): d.ellipse(((x-r)*S,(y-r)*S,(x+r)*S,(y+r)*S),fill=c)
 for path in paths[ch]:
  if style=='Vector Terminal':
   line(path,(8,63,24),4.4); line(path,(19,151,54),2.7); line(path,(164,255,174),1.3)
  elif style=='Circuit Trace':
   line(path,(6,74,88),4);line(path,(30,221,217),2.1)
   for x,y in path[::3]: dot(x,y,1.15,(255,182,85));dot(x,y,.48,(35,81,74))
   x,y=path[len(path)//2]; nx=max(1,min(16,x-3 if x>9 else x+3)); line([(x,y),(nx,y-2)],(20,176,171),.7);dot(nx,y-2,.8,(255,178,89))
  elif style=='Blueprint':
   line(path,(21,100,151),4);line(path,(217,241,238),2.7)
   for x,y in path[::4]: line([(x-1,y),(x+1,y)],(255,153,78),.75)
  elif style=='Hologram':
   line([(x-1,y) for x,y in path],(21,126,173),3.6);line([(x+1,y) for x,y in path],(139,53,193),3.5);line(path,(178,244,255),2.2)
  elif style=='Modular Robotics':
   line(path,(69,84,102),5.5);line(path,(209,222,215),3.6)
   for x,y in path[::3]:
    d.rectangle(((x-1)*S,(y-.7)*S,(x+1)*S,(y+.7)*S),fill=(39,55,68));dot(x,y,.45,(255,162,48))
  else:
   line(path,(42,114,178),2.2);line(path,(142,221,255),1.1)
   for i,(x,y) in enumerate(path):
    dot(x,y,1.35 if i%2==0 else 1.0,(224,246,255) if i%3 else (255,211,136))
 if style=='Blueprint':
  line([(1,2),(1,6)],(72,149,184),.4);line([(16,29),(16,34)],(72,149,184),.4)
 if style=='Hologram':
  for y in (10,19,27): line([(2,y),(16,y)],(45,92,125),.35)
 return im.resize((18,36),Image.Resampling.LANCZOS)

def build():
 font=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',21)
 small=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',14)
 sheet=Image.new('RGB',(1000,945),(21,25,31));d=ImageDraw.Draw(sheet)
 d.text((20,14),'SIX TECH FONT DIRECTIONS  /  10:23',font=font,fill=(237,240,244))
 for i,style in enumerate(styles):
  y=54+i*145
  d.text((24,y),style,font=font,fill=(240,240,240))
  canvas=Image.new('RGB',(128,48));
  for j,ch in enumerate('1023'):
   x=22+j*18+(6 if j>=2 else 0);canvas.paste(render(ch,style),(x,6))
  cd=ImageDraw.Draw(canvas); cd.ellipse((58,17,60,19),fill=(208,244,240));cd.ellipse((58,29,60,31),fill=(208,244,240))
  canvas.resize((768,288),Image.Resampling.NEAREST).save(ROOT/(style.lower().replace(' ','-')+'.png'))
  sheet.paste(canvas.resize((640,240),Image.Resampling.NEAREST).resize((320,120),Image.Resampling.NEAREST),(265,y))
  sheet.paste(canvas.resize((128,48),Image.Resampling.NEAREST),(650,y+35))
  d.text((800,y+50),'native size',font=small,fill=(155,170,185))
 sheet.save(ROOT/'tech-fonts-1023.png')
if __name__=='__main__': build()
