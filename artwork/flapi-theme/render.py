"""Generate Flapi from Flap's editable drawing functions, without changing Flap."""
from pathlib import Path
import importlib.util, json, hashlib
from PIL import Image, ImageDraw, ImageFont
import io

ROOT=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('flap',ROOT.parent/'flap-theme'/'render.py')
flap=importlib.util.module_from_spec(spec);spec.loader.exec_module(flap)
expected={'font':(234,36),'weather':(256,22),'moon':(112,14),'trend':(60,14),'ampm':(20,24),'ampmtext':(20,24),'dot':(4,4),'units':(24,24),'wifi-off':(20,20),'settings':(32,32),'grid':(32,32),'glucose':(56,20),'graph':(180,80)}

def save_png(im,path):
 b=io.BytesIO();im.save(b,format='PNG')
 temp=path.with_suffix('.png.tmp');temp.write_bytes(b.getvalue());temp.replace(path)

def main():
 ROOT.mkdir(exist_ok=True)
 # Untiled auxiliary images remain legible on the clock's black background.
 auxiliaries=flap.supporting()
 flap.WHITE=(8,8,8);flap.TILE=(245,245,245);flap.EDGE=(145,145,145);flap.SEAM=(178,178,178)
 # Darker accent colours are legible on a white card.
 flap.SUN=(190,104,0);flap.RAIN=(0,91,175);flap.MOON=(35,83,157)
 flap.CLOUD=(93,105,117);flap.SNOW=(20,108,169)
 assets={'font':flap.sheet([flap.digit(ch) for ch in '0123456789-CF']),
         'weather':flap.sheet([flap.weather(i) for i in range(8)]),
         'trend':flap.sheet([flap.arrow(i) for i in range(5)])}
 # Preserve the luminous portion of each phase as white, against the dark
 # unlit disc; black illuminated areas would be indistinguishable from it.
 flap.WHITE=(255,255,255)
 assets['moon']=flap.sheet([flap.moon(i) for i in range(8)])
 flap.WHITE=(8,8,8)
 assets.update(flap.supporting())
 for name in ('dot','units','glucose','graph'):assets[name]=auxiliaries[name]
 checks={}
 for name,im in assets.items():
  assert im.size==expected[name]
  for ext in ('png','jpg'):
   path=ROOT/f'flapi-{name}.{ext}'
   im.save(path,**({'quality':100,'subsampling':0} if ext=='jpg' else {}))
   with Image.open(path) as check:
    assert check.size==expected[name];check.verify()
   checks[path.name]=hashlib.sha256(path.read_bytes()).hexdigest()
 (ROOT/'validation.json').write_text(json.dumps({'sizes':expected,'sha256':checks},indent=2)+'\n')
 preview(assets)
 print('Verified 13 Flapi atlases in PNG and JPEG, with existing dimensions.')

def preview(a):
 sp=importlib.util.spec_from_file_location('layout',ROOT.parent/'font-concepts'/'render_concepts.py')
 lay=importlib.util.module_from_spec(sp);sp.loader.exec_module(lay)
 lay.THEMES={'flapi':{'title':'Flapi','subtitle':'White cards, black glyphs','ink':(255,255,255),'blue':(194,194,194)}}
 lay.moon=lambda theme,i,size=14:a['moon'].crop((i*14,0,(i+1)*14,14)).resize((size,size),Image.Resampling.NEAREST)
 f=ImageFont.truetype('C:/Windows/Fonts/arial.ttf',20)
 board=Image.new('RGB',(1100,920),(24,27,31));d=ImageDraw.Draw(board);white=(255,255,255)
 d.text((20,15),'FLAPI  /  WHITE CARDS',font=f,fill=white)
 board.paste(a['font'].resize((936,144),Image.Resampling.NEAREST),(20,50))
 d.text((20,208),'WEATHER: CLEAR / FEW CLOUDS / SCATTERED / OVERCAST / RAIN / THUNDER / SNOW / FOG',font=f,fill=white)
 board.paste(a['weather'].resize((1024,88),Image.Resampling.NEAREST),(20,240))
 d.text((20,342),'MOON PHASES          TREND ARROWS          AM / PM',font=f,fill=white)
 for x,n in ((20,'moon'),(510,'trend'),(810,'ampm')):
  im=a[n];board.paste(im.resize((im.width*4,im.height*4),Image.Resampling.NEAREST),(x,375))
 d.text((20,490),'WIFI / UNITS / GLUCOSE / SETTINGS / GRID',font=f,fill=white)
 x=20
 for n in ('wifi-off','units','glucose','settings','grid'):
  im=a[n];board.paste(im.resize((im.width*4,im.height*4),Image.Resampling.NEAREST),(x,525));x+=im.width*4+20
 d.text((20,685),'DAY / NIGHT / WEATHER — 128 × 128 SCENES, ENLARGED',font=f,fill=white)
 for x,kind in ((20,'day'),(300,'night'),(580,'weather')):
  im=lay.scene('flapi',kind,a)
  # Match the white dot image used on the black display background.
  px=im.load()
  for yy in range(im.height):
   for xx in range(im.width):
    if px[xx,yy]==(244,225,184):px[xx,yy]=white
  save_png(im,ROOT/(kind+'-128.png'))
  board.paste(im.resize((192,192),Image.Resampling.NEAREST),(x,720))
 save_png(board,ROOT/'theme-preview.png')

if __name__=='__main__':main()
