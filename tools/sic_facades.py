"""Panel seams, window reveals and metal mullions for the local building atlases."""
import numpy as np
from PIL import Image


def save_maps(path, height, glass, metal):
    normal = np.stack([(np.roll(height,1,axis)-np.roll(height,-1,axis))*.5
                       for axis in (1,0)]+[np.ones_like(height)],axis=-1)
    normal /= np.linalg.norm(normal,axis=-1,keepdims=True)
    rgb = np.rint(128+127*normal).astype(np.uint8)
    arm = np.stack([np.where(height<0,228,255),np.where(glass,69,np.where(metal,126,196)),
                    np.where(metal,157,0)],axis=-1).astype(np.uint8)
    for suffix,data in [("_normal",rgb),("_arm",arm)]:
        Image.fromarray(data).save(path.with_name(path.stem+suffix+".png"))


def bake(folder):
    # The original venue prototypes share a single byte-identical tile sheet.
    # Point matching MTLs at one shared set. Leave any custom atlas alone.
    source = folder/"main_grandstand_diffuse.png"
    if source.exists():
        atlas = folder/"venue.png"
        sheet = source.read_bytes()
        atlas.write_bytes(sheet)
        for image in folder.glob("*_diffuse.png"):
            mtl = image.with_name(image.name.removesuffix("_diffuse.png")+".mtl")
            if mtl.exists() and image.read_bytes()==sheet:
                original = mtl.read_text()
                if image.name in original:
                    mtl.write_text(original.replace(image.name,atlas.name))
        y,x = np.indices((2048,2048),dtype=np.int32)
        tile = (y//256)*8+x//256
        curtain = np.isin(tile,[6,7,9,22])
        bars = (x%32<3)|(y%64<3)
        metal = (curtain & bars) | np.isin(tile,[4,5,15,23,25])
        height = np.where(curtain,np.where(bars,.35,-.27),
                          np.where((x%128<2)|(y%128<2),-.14,0.)).astype('f')
        save_maps(atlas,height,curtain&~bars,metal)
    y,x = np.indices((512,512))
    for name in ("office","workshop","residence"):
        a,b = (11,92) if name=="residence" else (2,119)
        window = (x%64>=a)&(x%64<=64-a)&(y%128>=21)&(y%128<=b)
        mullion = window & (abs(x%64-32)<=1)
        glass = window & ~mullion
        height = np.where(glass,-.65,np.where(y%128<12,.33,0.))
        save_maps(folder/(name+".png"),height,glass,mullion)
