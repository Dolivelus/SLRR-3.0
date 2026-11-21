#!/usr/bin/env python3
"""
Independent reference for TyreCalculations.setVars, transcribed directly from
the shipped TyreCalculations.java. Computed in float32 to match the engine's
single-precision fields. Nothing here touches the host or the bytecode.
"""
import numpy as np

f32 = np.float32

LOADIDX = {62:265,63:272,64:280,65:290,66:300,67:307,68:315,69:325,70:335,
           71:345,72:355,73:365,74:375,75:387,76:400,77:412,78:425,79:437,
           80:450,81:462,82:475,83:487,84:500,85:515,86:530,87:545,88:560,
           89:580,90:600,91:615,92:630,93:650,94:670,95:690,96:710,97:730,
           98:750,99:775,100:800,101:825,102:850,103:875,104:900,105:925,
           106:950,107:975,108:1000,109:1030,110:1060,111:1090,112:1120,
           113:1150,114:1180,115:1215}


def sqrt(x):
    # the engine's Math.sqrt native returns 0 for non-positive input
    return f32(0.0) if x <= 0 else f32(np.sqrt(f32(x)))


def set_vars(tyreWidth, aspectRatio, rimWidth, airPressure, weightOnWheel,
             index=102, vscf=3.1416, ff=3.05, fr=0.776):
    tyreWidth, aspectRatio = f32(tyreWidth), f32(aspectRatio)
    rimWidth, airPressure = f32(rimWidth), f32(airPressure)
    weightOnWheel = f32(weightOnWheel)
    vscf, ff, fr = f32(vscf), f32(ff), f32(fr)

    loadIndex = f32(LOADIDX.get(index, 1215))

    if aspectRatio >= 80:                      drim = tyreWidth*f32(0.7)/f32(25.4)
    elif aspectRatio <= 79 and aspectRatio >= 60: drim = tyreWidth*f32(0.75)/f32(25.4)
    elif aspectRatio <= 59 and aspectRatio >= 50: drim = tyreWidth*f32(0.8)/f32(25.4)
    elif aspectRatio <= 49 and aspectRatio >= 45: drim = tyreWidth*f32(0.85)/f32(25.4)
    elif aspectRatio <= 44 and aspectRatio >= 30: drim = tyreWidth*f32(0.9)/f32(25.4)
    else:                                      drim = tyreWidth*f32(0.925)/f32(25.4)

    dr = f32(rimWidth * f32(25.4))
    h  = f32(tyreWidth * aspectRatio / f32(100))
    cr = f32(ff * ((f32(2)*h) + dr))
    rs = f32((f32(0.5)*dr) + (fr*h))
    d  = f32((f32(2)*h) + dr)
    stifrate  = f32(loadIndex / ((d/f32(2)) - rs))
    vstifrate = f32(((((vscf*d)/f32(3.1416))/f32(2))/(d/f32(2)))
                    * (airPressure/f32(2.5)) * stifrate)
    crnrld = weightOnWheel
    vdfl   = f32(crnrld / vstifrate)
    vsrd   = f32((d/f32(2)) - vdfl)
    vsecht = f32((d/f32(2)) - (dr/f32(2)) - vdfl)
    statcpw = f32((f32(1.075)-(f32(0.005)*aspectRatio)) * (tyreWidth*f32(1.001)))
    vcpw = f32(statcpw
               * (((f32(-0.019355)*airPressure)+f32(0.04))+f32(1))
               * (((f32(0.000000079)*(crnrld*crnrld))
                   +(f32(0.000074023)*crnrld))+f32(1)))
    chordr = sqrt((((tyreWidth-statcpw)/f32(2))*((tyreWidth-statcpw)/f32(2)))
                  + ((h/f32(2))*(h/f32(2))))
    vsecwth = f32(sqrt((chordr*chordr)-((vsecht/f32(2))*(vsecht/f32(2))))*f32(2)
                  + vcpw)
    statcpl = f32(sqrt((d/f32(2))*(d/f32(2)) - (vsrd*vsrd)) * f32(2))
    vcpl = f32(statcpl
               * (((f32(0.009874)*(airPressure*airPressure))
                   -(f32(0.117384)*airPressure))+f32(1.32))
               * (((f32(0.000000035)*(crnrld*crnrld))
                   +(f32(0.000172792)*crnrld))+f32(0.49)))
    cpa = f32((vcpl*vcpw)/f32(100))
    return dict(getTyreHeight=vsecht, getTyreWidth=vsecwth,
                getContactPatchWidth=vcpw, getContactPatchArea=cpa,
                getStiffnessRate=vstifrate)


if __name__ == '__main__':
    r = set_vars(195, 55, 6, 1, 150)
    for k in ('getTyreHeight','getTyreWidth','getContactPatchWidth',
              'getContactPatchArea','getStiffnessRate'):
        print('%-22s %.6f' % (k, r[k]))
