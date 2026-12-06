"""Reproducible, cell-local optical refinement of the Frixos bitmap strips.

Run from any directory. Originals are captured once and never overwritten.
Pillow and numpy are required. PNG masters avoid repeated JPEG generations.
"""
from pathlib import Path
import hashlib
import io
import json
import shutil
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parent
SOURCE = ROOT.parent / 'fonts'
ORIGINAL = ROOT / 'originals'
MASTERS = ROOT / 'masters'
S = 8
NAMES = ['bold', 'default', 'light', 'lcd', 'nixie', 'ficasso',
         'lichten', 'robrito', 'kablame', 'kablamo', 'kaboom']


def canvas():
    return Image.new('L', (18*S, 36*S))


def polygon(im, pts, fill=255):
    ImageDraw.Draw(im).polygon([(round(x*S), round(y*S)) for x, y in pts], fill=fill)


def line(im, pts, width, fill=255, round_ends=False):
    d = ImageDraw.Draw(im)
    d.line([(round(x*S), round(y*S)) for x, y in pts], fill=fill,
           width=round(width*S), joint='curve')
    if round_ends:
        r = width / 2
        for x, y in (pts[0], pts[-1]):
            d.ellipse(((x-r)*S, (y-r)*S, (x+r)*S, (y+r)*S), fill=fill)


def ellipse(im, box, fill=255):
    ImageDraw.Draw(im).ellipse(tuple(round(v*S) for v in box), fill=fill)


def small(im):
    # Area averaging: no ringing outside the designed outline.
    return im.resize((18, 36), Image.Resampling.BOX)


def unit_mask(name, char):
    im = canvas()
    if name == 'lcd':
        if char == '-':
            polygon(im, [(3,16),(14,16),(16,18),(14,20),(3,20),(1,18)])
        else:
            # A square degree ring and separate, chamfered letter segments.
            polygon(im, [(5,2),(12,2),(12,9),(5,9)])
            polygon(im, [(7,4),(10,4),(10,7),(7,7)], 0)
            polygon(im, [(5,13),(13,13),(15,15),(13,17),(5,17),(3,15)])
            polygon(im, [(2,16),(5,18),(5,22),(3,24),(2,23)])
            polygon(im, [(2,25),(3,24),(5,26),(5,30),(2,33)])
            if char == 'C':
                polygon(im, [(3,34),(6,31),(13,31),(15,33),(14,34)])
            else:
                polygon(im, [(6,22),(12,22),(14,24),(12,26),(6,26),(4,24)])
        return small(im)

    playful = name in ('kablame', 'kablamo', 'kaboom')
    width = {'bold':3.5, 'default':3.5, 'light':1.65, 'nixie':2.1,
             'ficasso':3.5, 'lichten':2.5, 'robrito':3.2}.get(name, 3.0)
    if char == '-':
        if playful:
            polygon(im, [(2,16.5),(13.5,16),(15,18),(13.5,20),(2,19.5)])
        elif name == 'ficasso':
            polygon(im, [(2,16),(15,16.5),(14,20),(2,20)])
        else:
            line(im, [(3,18),(14,18)], width, round_ends=name == 'nixie')
        return small(im)

    # The degree has a >=3px clear interior, separated from the letter.
    ring_w = {'bold':1.8, 'default':1.8, 'light':1.3, 'nixie':1.6}.get(name, 1.7)
    ellipse(im, (5,2,12,9))
    ellipse(im, (5+ring_w,2+ring_w,12-ring_w,9-ring_w), 0)
    if char == 'C':
        if name == 'ficasso':
            pts = [(14,16),(11,14),(6,14.5),(3,19),(3.8,28),(7,32),(12,31),(14,28)]
        elif playful:
            pts = [(14,17),(12,14.5),(7,14),(4,17),(3.5,24),(5,30),(8,32),(12,31),(14,28)]
        else:
            # Elliptical C with broad aperture and level upper/lower terminals.
            pts = [(9+5.2*np.cos(t),23+9*np.sin(t))
                   for t in np.linspace(np.deg2rad(-50), np.deg2rad(-310), 80)]
        line(im, pts, width, round_ends=name in ('light','nixie') or playful)
    else:
        if name == 'ficasso':
            polygon(im, [(3,14),(15,13.5),(14,17),(7,17.5),(6.5,22),(13,22.5),
                         (12.5,26),(6,25.5),(5.5,33),(2.5,32)])
        elif playful:
            line(im, [(5,32),(4.5,14.5),(14,14.5)], width, round_ends=True)
            line(im, [(5,23),(12,23)], width, round_ends=True)
        else:
            line(im, [(5,32.5),(5,14.5),(14,14.5)], width)
            line(im, [(5,23),(12.5,23)], width)
    if playful:
        # Characteristic protrusions stay at terminals, not through the stem.
        line(im, [(7,14.5),(7,11.5)], 1.2)
        line(im, [(11,15),(12,12)], 1.2)
        if char == 'C':
            line(im, [(7,31),(6,34)], 1.2)
        else:
            line(im, [(4,31),(2,33)], 1.2)
            line(im, [(5,31),(7,34)], 1.2)
    return small(im)


def patterned_fill(name, char):
    # Broad colour planes replace subpixel decoration; all detail is clipped
    # to the letter silhouette. Rings are treated separately below.
    im = Image.new('RGB', (18,36), (250,250,250))
    d = ImageDraw.Draw(im)
    if name == 'ficasso':
        im.paste((225,118,27), (0,0,18,36))
        d.polygon([(0,12),(9,16),(8,35),(0,35)], fill=(211,66,36))
        d.polygon([(8,12),(18,12),(18,26),(9,22)], fill=(33,139,157))
        d.polygon([(7,25),(18,27),(18,36),(8,36)], fill=(235,181,65))
        d.line([(3,21),(7,20)], fill=(255,221,119), width=2)
        d.point((5,21), fill=(32,30,24))
    elif name == 'lichten':
        im.paste((255,224,35), (0,0,18,36))
        d.polygon([(0,12),(6,12),(7,36),(0,36)], fill=(238,242,238))
        d.line([(5,17),(5,30)], fill=(72,167,226), width=1)
        for y in range(17,33,4):
            d.point((12,y), fill=(81,100,173))
    elif name == 'robrito':
        d.polygon([(0,12),(10,12),(7,21),(0,24)], fill=(255,219,26))
        d.polygon([(9,12),(18,12),(18,23),(7,21)], fill=(37,205,222))
        d.polygon([(0,22),(9,21),(10,28),(0,30)], fill=(243,80,143))
        d.polygon([(8,27),(18,26),(18,36),(8,36)], fill=(66,222,134))
        d.line([(2,17),(8,19)], fill=(250,250,250), width=1)
        d.line([(2,29),(8,31)], fill=(250,250,250), width=1)
    elif name == 'kablame':
        im.paste((255,65,44), (0,0,18,36))
        d.rectangle((0,18,5,21), fill=(48,235,245))
        d.rectangle((4,27,9,29), fill=(255,225,45))
        d.rectangle((10,22,16,25), fill=(111,247,45))
        if char == '-':
            im.paste((132,244,42), (0,0,18,36))
            d = ImageDraw.Draw(im)
            d.rectangle((7,17,9,18), fill=(255,235,52))
    elif name == 'kaboom':
        a = np.empty((36,18,3), dtype=np.uint8)
        top = np.array((255,123,58)); bottom = np.array((246,82,155))
        for y in range(36):
            a[y,:,:] = top*(1-y/35) + bottom*y/35
        im = Image.fromarray(a)
    return im


def render_unit(name, char):
    mask = unit_mask(name,char)
    if name == 'nixie':
        core = np.asarray(mask,dtype=float)/255
        halo = np.asarray(mask.filter(ImageFilter.GaussianBlur(1.2)),dtype=float)/255
        bloom = np.asarray(mask.filter(ImageFilter.GaussianBlur(2.6)),dtype=float)/255
        # Two additive warm halos match the red/orange tube glow of the digits.
        # The degree's centre stays hollow even with the wider bloom.
        cavity = np.ones((36,18))
        if char != '-':
            yy,xx = np.mgrid[:36,:18]
            radius = np.sqrt((xx-8.5)**2 + (yy-5.5)**2)
            cavity = np.clip(radius/2.3, .15, 1)**2
        a = np.zeros((36,18,3))
        for ch,(c,h,b) in enumerate(zip((255,226,70),(410,72,4),(220,20,3))):
            a[:,:,ch] = core*c + (1-core)*(halo*h + bloom*b)*cavity
        return Image.fromarray(np.clip(a,0,255).astype('uint8'))
    fill = patterned_fill(name,char)
    if char != '-' and name not in ('bold','default','light','lcd','kablamo'):
        # A uniform ring is more recognisable than a miniature colour mosaic.
        ImageDraw.Draw(fill).rectangle((0,0,17,10), fill=(255,220,91))
    return Image.composite(fill, Image.new('RGB',(18,36)), mask)


def refine_digit(im, name, digit):
    a = np.asarray(im,dtype=float)
    peak = a.max(axis=2)
    if name in ('bold','default','light','lcd','kablamo'):
        lum = a.mean(axis=2)
        # Remove JPEG haze; keep partial edge coverage rather than thresholding.
        lum = np.clip((lum-5)*255/245,0,255)
        if name == 'light':
            lum = 255*(lum/255)**0.91
        a = np.repeat(lum[:,:,None],3,axis=2)
        if name in ('bold','default') and digit in (6,8,9):
            # Open only the interior edge of enclosed bowls, by <1 pixel.
            y0,y1 = ((20,29) if digit == 6 else (7,14) if digit == 8 else (6,15))
            for y in range(y0,y1):
                for x in range(6,11):
                    if 40 < lum[y,x] < 190:
                        a[y,x] *= 0.72
    elif name == 'nixie':
        # Retain the original halo; lift the weaker luminous cores slightly.
        core = (a[:,:,1]>95) & (a[:,:,0]>150)
        a[:,:,1][core] = np.minimum(255, a[:,:,1][core]*1.06)
        a[:,:,2][core] = np.minimum(255, a[:,:,2][core]*1.08)
    else:
        # Lift dark coloured structural strokes without filling black holes.
        lum = a @ np.array([0.2126,0.7152,0.0722])
        amount = {'ficasso':0.16,'lichten':0.06,'robrito':0.10,
                  'kablame':0.07,'kaboom':0.14}[name]
        gate = np.clip((peak-28)/65,0,1) * np.clip((160-lum)/100,0,1)
        if name == 'kaboom':
            a *= 1 + .12*gate[:,:,None]
        a += (255-a)*(amount*gate[:,:,None])
        a[peak<12] = 0
    if name == 'kablamo':
        # Clear antialiased rims of tiny enclosed decorative holes only.
        # Flood-fill dark regions; exterior black is not changed.
        lum = a.mean(axis=2)
        dark = lum < 100
        seen = set()
        for sy in range(36):
            for sx in range(18):
                if not dark[sy,sx] or (sx,sy) in seen:
                    continue
                todo=[(sx,sy)]; region=[]; touches=False
                seen.add((sx,sy))
                while todo:
                    x,y=todo.pop(); region.append((x,y))
                    touches |= x in (0,17) or y in (0,35)
                    for nx,ny in ((x-1,y),(x+1,y),(x,y-1),(x,y+1)):
                        if 0<=nx<18 and 0<=ny<36 and dark[ny,nx] and (nx,ny) not in seen:
                            seen.add((nx,ny)); todo.append((nx,ny))
                if not touches and len(region)<=12:
                    for x,y in region:
                        a[y,x] *= .6
                        for nx,ny in ((x-1,y),(x+1,y),(x,y-1),(x,y+1)):
                            if 0<=nx<18 and 0<=ny<36 and 100<=lum[ny,nx]<180:
                                a[ny,nx] *= .8
    return Image.fromarray(np.clip(a,0,255).astype('uint8'))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_image(im, path, **kwargs):
    # Replace finished files atomically; Windows preview/indexing may hold the
    # previous image open and interfere with Pillow's truncate-in-place save.
    stream=io.BytesIO()
    im.save(stream,format='JPEG' if path.suffix == '.jpg' else 'PNG',**kwargs)
    temporary=path.with_suffix(path.suffix+'.tmp')
    temporary.write_bytes(stream.getvalue())
    temporary.replace(path)


def sample(im, indices):
    out = Image.new('RGB',(18*len(indices),36))
    for j,index in enumerate(indices):
        out.paste(im.crop((index*18,0,index*18+18,36)),(j*18,0))
    return out


def previews():
    font = ImageFont.truetype('C:/Windows/Fonts/arial.ttf',18)
    names = [n for n in NAMES if n != 'default']
    comparison = Image.new('RGB',(1920, len(names)*185+45),(29,31,35))
    d = ImageDraw.Draw(comparison)
    d.text((10,8),'ORIGINAL — 4× nearest-neighbour',font=font,fill='white')
    d.text((970,8),'REFINED — 4× nearest-neighbour',font=font,fill='white')
    readings = Image.new('RGB',(1200,len(names)*185+45),(29,31,35))
    r = ImageDraw.Draw(readings)
    r.text((10,8),'REFINED: −8°C / −12°F / 28°C',font=font,fill='white')
    r.text((925,8),'0.5px blur check',font=font,fill='white')
    for i,name in enumerate(names):
        y = 45+i*185
        d.text((10,y),name,font=font,fill='white')
        before=Image.open(ORIGINAL/f'{name}-font.jpg').convert('RGB')
        after=Image.open(SOURCE/f'{name}-font.jpg').convert('RGB')
        comparison.paste(before.resize((936,144),Image.Resampling.NEAREST),(10,y+28))
        comparison.paste(after.resize((936,144),Image.Resampling.NEAREST),(970,y+28))
        r.text((10,y),name,font=font,fill='white')
        for x,indices in [(10,[10,8,11]),(300,[10,1,2,12]),(660,[2,8,11])]:
            s=sample(after,indices)
            readings.paste(s.resize((s.width*4,144),Image.Resampling.NEAREST),(x,y+28))
        # Same reading with slight blur for qualitative sensitivity inspection.
        s=sample(after,[10,8,11]).filter(ImageFilter.GaussianBlur(.5))
        readings.paste(s.resize((216,144),Image.Resampling.NEAREST),(950,y+28))
    save_image(comparison,ROOT/'before-after.png')
    save_image(readings,ROOT/'temperature-readings.png')


def main():
    ORIGINAL.mkdir(exist_ok=True)
    MASTERS.mkdir(exist_ok=True)
    records=[]
    for name in NAMES:
        target=SOURCE/f'{name}-font.jpg'
        backup=ORIGINAL/target.name
        if not backup.exists():
            shutil.copy2(target,backup)
        original=Image.open(backup).convert('RGB')
        assert original.size == (234,36), (name,original.size)
        result=Image.new('RGB',(234,36))
        for i in range(10):
            cell=original.crop((i*18,0,(i+1)*18,36))
            result.paste(refine_digit(cell,name,i),(i*18,0))
        for i,char in enumerate(('-', 'C','F'),10):
            result.paste(render_unit(name,char),(i*18,0))
        save_image(result,MASTERS/f'{name}-font.png')
        save_image(result,target,quality=100,subsampling=0,optimize=True)
        decoded=Image.open(target).convert('RGB')
        assert decoded.size == (234,36)
        with Image.open(target) as check:
            assert check.format == 'JPEG'
        # Verify the exported degree rings are still hollow and C stays open.
        decoded_array=np.asarray(decoded)
        ring_centres=[int(decoded_array[5, i*18+8].max()) for i in (11,12)]
        ring_luma=[float(decoded_array[5, i*18+8] @ np.array([.2126,.7152,.0722])) for i in (11,12)]
        assert max(ring_luma)<40, (name,'degree hole filled',ring_luma)
        assert decoded_array[23,11*18+12:12*18].max()<60, (name,'C aperture closed')
        records.append({'font':name,'size':[234,36],'cell_size':[18,36],
                        'degree_hole_peak_rgb':ring_centres,
                        'degree_hole_luma':ring_luma,
                        'original_sha256':digest(backup),'refined_sha256':digest(target),
                        'changed_pixels_per_cell':[int(np.any(np.asarray(original)[:,i*18:(i+1)*18] !=
                                                              np.asarray(decoded)[:,i*18:(i+1)*18],axis=2).sum())
                                                   for i in range(13)]})
    assert (SOURCE/'bold-font.jpg').read_bytes() == (SOURCE/'default-font.jpg').read_bytes()
    (ROOT/'validation.json').write_text(json.dumps(records,indent=2)+'\n')
    previews()
    print('Refined 11 strips; all 143 cells remain 18x36; Bold/Default identical.')


if __name__ == '__main__':
    main()
