#Requires -Version 7.0
# Draws the app's icon, the PS3 Eye from the front: ps3eye.ico (16 to 256 pixels) and ps3eye-256.png, next to this script by default.
# Also the picture at the left of the setup's first and last page, for five display scalings: setup-100.bmp to setup-300.bmp.
param([string]$Directory = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
if (-not ('EyeFront' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using static System.Math;
public static class EyeFront {
    static double Sat(double s) { return Max(0,Min(1,s)); }
    static double Light(double x,double w) { return Exp(-x*x/(w*w)); }
    static double Dist(double x,double y) { return Sqrt(x*x+y*y); }
    static double Box(double x,double y,double w,double h,double r) {
        double a=Abs(x)-w+r,b=Abs(y)-h+r;
        return Dist(Max(a,0),Max(b,0))+Min(Max(a,b),0)-r;
    }
    static int RGB(double r,double g,double b) {
        return ((int)Min(255,Max(0,r))<<16)|((int)Min(255,Max(0,g))<<8)|(int)Min(255,Max(0,b));
    }
    static int Metal(double s) { return RGB(.92*s,s,1.12*s+3); }
    static int Pixel(double x,double y,int n) {
        // Front photo coordinates, normalized to the 256 px canvas.
        x*=2.21; y=(y-128)*2.21+277.5;
        double ax=Abs(x), v=y-308, r=Dist(x,v), top=y-59;
        bool tiny=n<=32;
        double w=y-324, b=Dist(x,w), l=(-.45*x-.89*w)/Max(1,b);
        double glass=n<=32?45:n<=64?37:30;
        if(b<glass) {
            double u=b/glass, a=Atan2(w,x);
            double cyan=Light(a-1.08,.88)*Light(u-.8,.17);
            double violet=Light(a+2.18,.85)*Light(u-.67,.28);
            double z=Light(Dist(x+9,w+10),12);
            double gleam=Dist(x+glass*.32,w+glass*.36)<glass*(tiny?.27:.16)?210:0;
            if(n>=96 && Dist(x-4,w+14)<2.4) gleam=145;
            return RGB(9+gleam+60*violet+22*z,11+gleam+120*cyan+65*z,
                22+gleam+135*cyan+95*violet+83*z+25*u);
        }
        // Thin red collar behind the projecting lens barrel.
        double collar=Dist(x,y-319);
        if(collar<79 && b>(tiny?59:n<=64?66:74))
            return RGB(186+52*l,16+18*l,28+17*l);
        if(b<74) {
            double s=9+Light(b-48,5)*(33-18*l)+Light(b-54,1.6)*35+
              Light(b-67,4)*(56+42*l)+Light(b-72,1.5)*(25-22*l);
            if(b>64 && b<71 && w<0 && ax<44) s+=74;
            if(tiny) s+=23;
            return Metal(s);
        }
        if(collar<79) return Metal(19+16*l);
        if(r<121 && y>=187) {
            if(n>=64 && Dist((ax-42)*.78,y-229)<5) return x<0?RGB(210,30,40):RGB(22,122,208);
            if(n>=128 && Abs(Dist(x,y-302)-87)<1.3 && ax<34 && v<0) return Metal(92);
            double s=11+54*Light(v+6,64)*Light(ax-84,43)+
              58*Light(r-118,9)*Light(v-28,51)+43*Light(x+25,64)*Light(v+62,23);
            return Metal((s+(tiny?33:0))*Sat((r-73)/13)+4);
        }
        // Softly rounded top, sloped lower wings.
        double d=Box(x,y-151,274,96,31);
        double low=283-24*Pow(ax/274,2.4);
        if(y>186) d=Box(x,y-low+110,273,110,40);
        if(d<=0) {
            double seam=y-187;
            if(seam<0) {
                double edge=Box(x,y-123,268,64,21);
                if(edge>0) return Metal(14+54*Light(d+3,2.6)+22*Sat((top-100)/25));
                double s=61+93*Light(top-20,14)+48*Light(top-101,21)-29*Light(ax-257,19);
                s+=40*Light(edge+5,3);
                if(n>=40) {
                    double step=Max(10,1220.0/n);
                    double meshY=top+0.00005*Pow(top-65,3);
                    double row=Round(meshY/(.866*step));
                    double q=(x+.00000036*x*x*x)/step+.5*(row%2);
                    double dx=q-Round(q),dy=meshY/step-.866*row;
                    if(Dist(dx,dy)<.34) s=6+.04*s;
                    else if(Dist(dx,dy-.064)<.36) s+=32;
                } else s*=.89;
                return Metal(s*(.55+.45*Sat(-edge/8)));
            }
            double s2=((tiny?59:37)+19*Light(seam-59,41)+12*Light(ax-260,12))*Sat(-d/5)*(.5+.5*Sat(seam/12))*Sat((r-117)/12);
            double led=Dist(ax-144,y-228), size=tiny?Max(20,391.0/n):n<=64?15:10.7;
            double glow=Light(led,size*1.65), core=led<size?1:0;
            double t=Light(Dist(ax-141,y-224),size*.55);
            if(led<size+3) s2=5;
            return x<0?RGB(s2+64*glow+192*core,s2+42*core+101*t,s2+25*core+83*t):
                RGB(s2+28*core+80*t,s2+24*glow+95*core+80*t,s2+5+65*glow+184*core);
        }
        if(ax<58 && y>325 && y<455-.002*x*x) return Metal(11+(14+27*Light(x+16,27))*Sat((r-120)/18));
        if(ax<164 && y>340) {
            double arc=Sqrt(1-x*x/(164*164));
            double h=y-440-Min(26,48*arc);
            if(y>440-48*arc && h<34) {
                double s=h<0?69+58*Light(x+121,46)+30*Light(x-112,29)-51*Light(x,75):
                  29+18*Light(x+72,88)+36*Light(ax-155,9);
                return Metal((s+(tiny?48:0))*(1-.65*Light(h,2))*(1-.55*Light(ax-137,2)*Sat(h)));
            }
        }
        return -1;
    }
    public static byte[] Render(int n) {
        int k=Max(4,768/n);
        byte[] data=new byte[n*n*4];
        for(int j=0;j<n;j++) for(int i=0;i<n;i++) {
            int b=0,g=0,r=0,a=0;
            for(int t=0;t<k;t++) for(int u=0;u<k;u++) {
                int c=Pixel((i+(u+.5)/k)*256/n-128,(j+(t+.5)/k)*256/n,n);
                if(c<0) continue;
                a++; b+=c&255; g+=(c>>8)&255; r+=c>>16;
            }
            if(a==0) continue;
            int o=(j*n+i)*4;
            data[o]=(byte)(b/a); data[o+1]=(byte)(g/a); data[o+2]=(byte)(r/a); data[o+3]=(byte)Round(255.0*a/(k*k));
        }
        return data;
    }
}
'@
}
$sizes = 16,20,24,32,40,48,64,80,96,128,256
$pngs = foreach ($n in $sizes) {
    $bmp = [System.Drawing.Bitmap]::new($n,$n)
    $bits = $bmp.LockBits([System.Drawing.Rectangle]::new(0,0,$n,$n),'WriteOnly','Format32bppArgb')
    [Runtime.InteropServices.Marshal]::Copy([EyeFront]::Render($n),0,$bits.Scan0,($n*$n*4))
    $bmp.UnlockBits($bits)
    $stream = [IO.MemoryStream]::new()
    $bmp.Save($stream,[System.Drawing.Imaging.ImageFormat]::Png)
    ,$stream.ToArray()
    $stream.Dispose()
    $bmp.Dispose()
}
$buf = [IO.MemoryStream]::new()
$w = [IO.BinaryWriter]::new($buf)
$w.Write([uint16]0)
$w.Write([uint16]1)
$w.Write([uint16]$sizes.Count)
$offset = 6+16*$sizes.Count
for ($i=0; $i -lt $sizes.Count; $i++) {
    $size = [byte]($sizes[$i]%256)
    $w.Write($size)
    $w.Write($size)
    $w.Write([uint16]0)
    $w.Write([uint16]1)
    $w.Write([uint16]32)
    $w.Write([uint32]$pngs[$i].Length)
    $w.Write([uint32]$offset)
    $offset += $pngs[$i].Length
}
foreach ($p in $pngs) { $w.Write($p) }
[IO.Directory]::CreateDirectory($Directory) | Out-Null
[IO.File]::WriteAllBytes((Join-Path $Directory 'ps3eye.ico'),$buf.ToArray())
[IO.File]::WriteAllBytes((Join-Path $Directory 'ps3eye-256.png'),$pngs[-1])
$w.Dispose()
$buf.Dispose()
foreach ($percent in 100,125,150,200,300) {
    $k = $percent/100
    $n = [int](128*$k)
    $eye = [System.Drawing.Bitmap]::new($n,$n)
    $bits = $eye.LockBits([System.Drawing.Rectangle]::new(0,0,$n,$n),'WriteOnly','Format32bppArgb')
    [Runtime.InteropServices.Marshal]::Copy([EyeFront]::Render($n),0,$bits.Scan0,($n*$n*4))
    $eye.UnlockBits($bits)
    $pic = [System.Drawing.Bitmap]::new([int](164*$k),[int](314*$k),'Format24bppRgb')
    $g = [System.Drawing.Graphics]::FromImage($pic)
    $g.Clear([System.Drawing.Color]::FromArgb(66,71,79))
    $g.DrawImageUnscaled($eye,[int](18*$k),[int](84*$k))
    $pic.Save((Join-Path $Directory "setup-$percent.bmp"),[System.Drawing.Imaging.ImageFormat]::Bmp)
    $g.Dispose(); $pic.Dispose(); $eye.Dispose()
}
