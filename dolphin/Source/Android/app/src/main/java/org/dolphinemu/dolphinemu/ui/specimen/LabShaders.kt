// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

/**
 * Prime Recomp: the shaders of the Field lab screen, from design/enemy/lab.html (change them there first: it runs in a browser).
 *
 * The room is finished pictures (91 positions of the door with the lamps on; the room with the lamps off, the ring dark and both).
 * Lamps, ring, the wall screen, the tank's water and the four creatures are live; one shadow map for the key lamp, a floor
 * reflection. ap: how far the door is open, pr: how much of the ring is lit, lamp: how bright the lamps are.
 */
object LabShaders {
    private const val HEADER =
        "#version 300 es\nprecision highp float;precision highp sampler2DArray;precision highp sampler2DShadow;\n"

    private const val COMMON = """
#define PI 3.14159265
uniform float ap,pr,lamp,dim,flash,clock,gun,burst;uniform vec3 ro,muz;uniform mat4 SM_;uniform sampler2DShadow SH;const vec3 T=vec3(.16,.75,1.);
float h1(vec2 p){p=fract(p*vec2(123.34,456.21));p+=dot(p,p+45.32);return fract(p.x*p.y);}
float lit(float a){return clamp(pr*48.-floor(a*48.),0.,1.);}
float shadow(vec3 p,float b){vec4 q=SM_*vec4(p,1);vec3 k=q.xyz/q.w*.5+.5;if(k.x<0.||k.y<0.||k.x>1.||k.y>1.)return 1.;k.z-=b;float s=0.,a=h1(gl_FragCoord.xy)*6.28;for(int i=0;i<8;i++){float f=(float(i)+.5)/8.,t=float(i)*2.4+a;s+=texture(SH,vec3(k.xy+vec2(cos(t),sin(t))*sqrt(f)*.004,k.z));}return s/8.;}
vec3 tm(vec3 c){c*=1.25;c=(c*(2.51*c+.03))/(c*(2.43*c+.59)+.14);return pow(clamp(c,0.,1.),vec3(1./2.2));}
vec2 tank(vec3 rd){vec2 a=ro.xz-vec2(2.12,1.),d=rd.xz;float A=dot(d,d),B=dot(a,d),D=B*B-A*(dot(a,a)-.3);return D>0.?vec2(-B-sqrt(D),-B+sqrt(D))/A:vec2(-1.);}
bool post(vec3 rd){for(int i=0;i<2;i++){float an=i==0?PI/3.-.3:PI-.3;vec2 c=vec2(2.12,1.)+.58*vec2(cos(an),sin(an)),d=normalize(rd.xz),e=c-ro.xz;if(abs(d.x*e.y-d.y*e.x)<.033)return true;}return false;}"""

    const val FULL_VERTEX = HEADER + "void main(){gl_Position=vec4(vec2(gl_VertexID&1,gl_VertexID>>1)*4.-1.,0,1);}"

    /** L: the door, lamps on; FL: the whole room, fewer positions; X: lamps off, ring dark, both */
    const val ROOM_FRAGMENT = HEADER + COMMON + """
out vec4 o;uniform sampler2DArray L,FL,X;uniform vec3 uu,vw,ww;uniform float zz;uniform vec4 crop,feet[5];uniform vec2 res;
vec3 at(sampler2DArray S,vec2 x,float k,float mx){k=min(k,mx);float a=floor(k);return mix(texture(S,vec3(x,a)).rgb,texture(S,vec3(x,min(a+1.,mx))).rgb,k-a);}
float ang(vec2 p){return mod(PI/2.-atan(p.y,p.x),2.*PI)/(2.*PI);}
void main(){vec2 f=vec2(gl_FragCoord.x,res.y-gl_FragCoord.y),x=f/res,uv=(gl_FragCoord.xy-.5*res)/res.y;vec3 rd=normalize(uv.x*uu+uv.y*vw+zz*ww);
 float k=clamp(ap/.72,0.,1.)*90.;vec2 c=(f-crop.xy)/crop.zz;float in1=smoothstep(0.,.07,min(min(c.x,c.y),min(1.-c.x,1.-c.y)));
 vec3 C=at(FL,x,k/15.,6.);if(in1>0.)C=mix(C,at(L,c,k,90.),in1);
 vec2 q=(ro+rd*((.07-ro.z)/rd.z)).xy;float r=length(q),a=ang(q),e=abs(r-.98);
 if(pr<1.){vec3 d=mix(texture(X,vec3(x,1)).rgb,texture(X,vec3(x,0)).rgb,lamp);float s=0.,sw=0.;for(int i=0;i<48;i++){float b=(float(i)+.5)/48.,t=PI/2.-b*2.*PI;vec2 z=q-.98*vec2(cos(t),sin(t));float k=1./(dot(z,z)+.012);s+=k*lit(b);sw+=k;}C=mix(d,C,mix(lit(a),s/sw,smoothstep(.04,.06,e)));}
 else if(lamp<1.)C=mix(texture(X,vec3(x,2)).rgb,C,lamp);
 vec2 s=(ro+rd*((.097-ro.z)/rd.z)).xy-vec2(-2.05,.12);if(abs(s.x)<.29&&abs(s.y)<.39){float wv=(.05*sin(s.x*38.-clock*5.)*exp(-30.*s.x*s.x)+.012*sin(s.x*130.+clock*9.))*(.75+.25*sin(clock*1.7)+gun);float v=smoothstep(.009,.003,abs(s.y+.05-wv))*step(abs(s.x),.28);
  float b=floor(s.x*18.),n=clock*1.6+h1(vec2(b,4.))*7.,h=mix(h1(vec2(b,floor(n))),h1(vec2(b,floor(n)+1.)),smoothstep(0.,1.,fract(n)));v+=step(abs(s.x),.28)*step(.3,fract(s.x*18.))*step(-.36,s.y)*smoothstep(.004,-.002,s.y+.36-.18*h)*.7;C+=vec3(.36,.7,.78)*v*.75;}
 float tf=(-1.62-ro.y)/rd.y;if(tf>0.){vec3 p=ro+rd*tf;vec2 tc=ro.xz-vec2(2.12,1.);float A=dot(rd.xz,rd.xz),B=dot(tc,rd.xz),Q=B*B-A*(dot(tc,tc)-.49);float free=smoothstep(-1.64,-1.56,p.x)*step(0.,p.z)*(Q>0.&&(-B-sqrt(Q))/A<tf?0.:1.);
  if(free>0.){float m=1.-.5*lamp*(1.-shadow(p,.002));for(int i=0;i<5;i++){vec2 d=p.xz-feet[i].xy;m*=1.-feet[i].w*exp(-dot(d,d)/(feet[i].z*feet[i].z));}C*=mix(1.,m,free);}}
 C+=T*flash*(.5*exp(-e*e*160.)+.11*exp(-e*2.2));C*=dim;o=vec4(C,1);}"""

    /** The tank's glass and water, over the Metroid */
    const val GLASS_FRAGMENT = HEADER + COMMON + """
out vec4 o;uniform vec3 uu,vw,ww;uniform float zz;uniform vec2 res;
void main(){vec2 uv=(gl_FragCoord.xy-.5*res)/res.y;if(uv.x<.36)discard;vec3 rd=normalize(uv.x*uu+uv.y*vw+zz*ww);vec2 t=tank(rd);if(t.x<0.||post(rd))discard;vec3 q=ro+rd*t.x;if(q.y<-1.13||q.y>.79)discard;
 vec3 n=normalize(vec3(q.x-2.12,0.,q.z-1.));float F=pow(1.-max(dot(n,-rd),0.),3.),bub=0.;
 for(int i=0;i<3;i++){float fi=float(i);vec2 b=vec2(atan(n.x,n.z)*(5.+fi*2.),q.y*(6.+fi*2.)-clock*(1.1+.5*fi));vec2 j=floor(b);float R=.05+.09*h1(j+5.);vec2 c=vec2(h1(j+fi*3.),h1(j+9.+fi))*.6+.2;c.x+=.06*sin(clock*2.+h1(j)*9.);float r=length(fract(b)-c);bub+=step(.78,h1(j+1.7))*(smoothstep(.03,0.,abs(r-R))*.6+smoothstep(.04,0.,length(fract(b)-c-vec2(-R*.4,R*.4))));}
 bub*=smoothstep(.79,.6,q.y)*smoothstep(-1.13,-.95,q.y);
 float a=.2+.42*min(1.,(t.y-t.x)*.5)*smoothstep(1.2,-1.4,q.y);vec3 add=vec3(.27,.62,.45)*(F*.5+bub*.3)+vec3(.6,.8,.85)*(smoothstep(.06,0.,abs(n.x+.62))*.3+smoothstep(.02,0.,abs(n.x+.48))*.18)*mix(.4,1.,lamp);
 vec3 wat=vec3(.19,.50,.37)*(.92+.08*sin(q.y*5.+clock*.8+q.x*3.));o=vec4((wat*a+add)*dim,a);}"""

    /** bones: how many the creature has (three rows of B each); four bones per vertex */
    fun creatureVertex(bones: Int) = HEADER + """layout(location=0) in vec3 p;layout(location=1) in vec3 n;layout(location=2) in vec2 a;layout(location=3) in vec2 b;layout(location=4) in vec2 e;layout(location=5) in vec2 d;layout(location=6) in vec4 w;layout(location=7) in vec4 i;
uniform mat4 VP_,G;uniform float mir;uniform vec4 B[${3 * bones}];out vec3 N,Wp;out vec2 uv0,uv1,uv2,uv3;
void main(){vec4 r0=vec4(0),r1=r0,r2=r0;for(int k=0;k<4;k++){int x=int(i[k]+.5)*3;r0+=B[x]*w[k];r1+=B[x+1]*w[k];r2+=B[x+2]*w[k];}vec4 v=vec4(p,1);Wp=(G*vec4(dot(r0,v),dot(r1,v),dot(r2,v),1)).xyz;N=mat3(G)*vec3(dot(r0.xyz,n),dot(r1.xyz,n),dot(r2.xyz,n));uv0=a;uv1=b;uv2=e;uv3=d;vec3 q=Wp;if(mir>0.)q.y=-3.24-q.y;gl_Position=VP_*vec4(q,1);}"""

    /** For the shadow map: depth only */
    const val DEPTH_FRAGMENT = HEADER + "in vec3 N;void main(){}"

    // scene.html's light without its ray-marched shadows: key lamp (shadow map), fill, daylight through the door, ring, tank, screen,
    // wall lamps, and the cannon
    private const val LIGHT = """
float ggx(vec3 n,vec3 v,vec3 l,float r){vec3 h=normalize(v+l);float a=r*r,nh=max(dot(n,h),0.),d=nh*nh*(a*a-1.)+1.;return a*a/(PI*d*d)*max(dot(n,l),0.)*.25/max(.1,dot(l,h));}
vec3 light(vec3 p,vec3 n,vec3 v,vec3 al,float rg,float wr,float S){vec3 df=al/PI,c;float f0=.04;vec3 l=vec3(-1.1,1.55,3.2)-p;float d=length(l);l/=d;
 c=lamp*vec3(.62,.86,1.)*8.5/(d*d+1.)*S*(df*max((dot(n,l)+wr)/(1.+wr),0.)+f0*ggx(n,v,l,rg));
 l=normalize(vec3(.7,.5,.5));float O=.55+.45*smoothstep(-1.7,-.3,p.y);c+=lamp*vec3(.95,.5,.25)*.55*(df*max(dot(n,l),0.)+f0*ggx(n,v,l,rg))*O;
 c+=mix(vec3(.03,.05,.06),vec3(.11,.17,.21),n.y*.5+.5)*mix(.22,1.,lamp)*(al+f0*(.8+.8*pow(1.-max(dot(n,v),0.),4.)))*O;
 vec3 s=vec3(0);for(int i=0;i<8;i++){float a=float(i)*PI/4.+.13;vec3 q=vec3(cos(a)*.98,sin(a)*.98,.13),e=q-p;float l2=dot(e,e);s+=lit(mod(PI/2.-a,2.*PI)/(2.*PI))*T*max((dot(n,e)/sqrt(l2)+wr)/(1.+wr),0.)/(l2+.06);}c+=s*.128*(al*.6+.05);
 float op=smoothstep(.1,.6,ap);l=vec3(0,.75,-2.2)-p;d=length(l);l/=d;vec2 k=(p+l*((-.13-p.z)/l.z)).xy;float th=smoothstep(ap+.1,ap-.1,length(k));vec3 BC=vec3(1.,.66,.4)*80.*op;c+=BC/(d*d+1.)*th*(df*max((dot(n,l)+wr)/(1.+wr),0.)+f0*ggx(n,v,l,max(rg,.25)));c+=BC*.004*pow(1.-max(dot(n,v),0.),3.)*max(dot(n,l)*.5+.5,0.)*O;
 l=vec3(2.12,-.2,1.)-p;d=length(l);c+=vec3(.2,1.,.55)*.32/(d*d+.25)*max(dot(n,l/d),0.)*al;l=vec3(-2.05,.1,.5)-p;d=length(l);c+=vec3(.15,.6,.9)*.16/(d*d+.15)*max(dot(n,l/d),0.)*(al+.02);
 l=muz-p;d=length(l);c+=vec3(1.,.36,.12)*(gun*.55+burst*7.)/(d*d+.05)*max((dot(n,l/d)+.2)/1.2,0.)*(al+.03);return c;}"""

    /** material: its number, which is part of the name of its function in `glsl` (Creatures.h) */
    fun creatureFragment(material: Int, m: Creature.Material): String {
        val blended = m.isBlended
        val added = m.isAdded
        val end = if (blended)
            "float F=pow(1.-max(dot(n,v),0.),3.),aa=${if (added) "0." else "clamp(max(a.a,.35)*.72+F*.5,0.,1.)"};c+=al*(.05+.5*F);c=c*aa+em*${if (added) "vec3(.16,.085,.03)" else ".45"};vec3 t=tm(c);o=vec4(t*A*dim,aa*A);"
        else
            "c+=em*.8;o=vec4(tm(c)*A*dim,A);"
        return HEADER + COMMON + LIGHT + """in vec3 N,Wp;in vec2 uv0,uv1,uv2,uv3;vec2 env;uniform vec3 U_,V_;uniform float vis,intank,mir;out vec4 o;uniform sampler2D t0,t1,t2,t3,t4,t5,t6,t7;${m.glsl}
 void main(){vec3 n=normalize(N),v=normalize(ro-Wp),dx=dFdx(Wp),dy=dFdy(Wp);env=vec2(dot(n,U_),-dot(n,V_))*.5+.5;float A=vis;if(intank>0.&&post(-v))discard;
 if(mir>0.){vec3 q=vec3(Wp.x,-3.24-Wp.y,Wp.z),d=q-ro;vec3 p=ro+d*((-1.62-ro.y)/d.y);if(q.y>-1.62||p.z<0.)discard;v=normalize(vec3(ro.x,-3.24-ro.y,ro.z)-Wp);float F=.1+.75*pow(1.-max(-normalize(d).y,0.),3.);A*=F*smoothstep(-1.64,-1.5,p.x)*.75*exp(-(Wp.y+1.62)*.7);}
 vec4 a=surf$material(vec4(1)),b=surf$material(vec4(0,0,0,1));${if (m.isCutOut) "if(a.a<.25)discard;" else ""}vec3 al=pow(max(a.rgb-b.rgb,0.),vec3(2.2)),em=pow(clamp(b.rgb,0.,1.),vec3(2.2));
 float L=dot(a.rgb,vec3(.33));vec3 gr=dFdx(L)*cross(dy,n)+dFdy(L)*cross(n,dx);float dt=dot(dx,cross(dy,n));gr*=sign(dt)/max(abs(dt),1e-9);n=normalize(n-gr*min(.012,.4/max(length(gr),1e-5)));if(dot(n,v)<0.)n=normalize(n-v*dot(n,v)*1.02);
 float S=intank>0.||mir>0.?1.:shadow(Wp+n*.02,.0015);vec3 c=light(Wp,n,v,al,${if (blended) ".16,.55" else ".42,.18"},S);if(intank>0.)c+=al*.34*(.6+.4*n.y);
 $end}"""
    }

    const val GLOW_VERTEX = HEADER +
            "uniform vec2 at;uniform float size;out vec2 q;void main(){q=vec2(gl_VertexID&1,gl_VertexID>>1)*2.-1.;gl_Position=vec4(at+q*size*vec2(.5625,1.),0,1);}"
    const val GLOW_FRAGMENT = HEADER +
            "in vec2 q;uniform vec3 col;uniform float star;out vec4 o;void main(){float r=length(q);float k=.06/(r*r+.06)*smoothstep(1.,.2,r);k+=star*(.012/(abs(q.y)+.012)+.5*.012/(abs(q.x)+.012))*smoothstep(1.,.0,r);o=vec4(col*k+vec3(.6)*star*smoothstep(.35,0.,r),0.);}"

    const val MOTE_VERTEX = HEADER +
            "uniform float clock;out float a;float h(float n){return fract(sin(n*91.7)*4371.3);}void main(){float i=float(gl_VertexID);float z=.4+h(i+3.)*1.6;vec2 p=vec2(h(i)*1.35-.35,h(i+7.)*2.2-1.1);p.x+=.05*sin(clock*.21*z+i);p.y=mod(p.y+clock*.009*z+1.1,2.2)-1.1;gl_Position=vec4(p,0,1);gl_PointSize=(2.+9.*pow(h(i+1.),5.))*z;a=(.12+.4*h(i+2.))*(.7+.3*sin(clock*1.3+i*2.));}"
    const val MOTE_FRAGMENT = HEADER +
            "in float a;uniform float dim;out vec4 o;void main(){float r=length(gl_PointCoord-.5)*2.;float k=a*smoothstep(1.,0.,r)*dim;o=vec4(vec3(.78,.9,1.)*k,0.);}"
}
