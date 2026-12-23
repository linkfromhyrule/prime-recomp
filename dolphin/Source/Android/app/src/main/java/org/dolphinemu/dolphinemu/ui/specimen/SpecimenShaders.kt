// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

/**
 * Prime Recomp: the shaders of the Specimen screen, from design/enemy/moving.html (change them there first: it runs in a browser).
 *
 * The room is made of finished pictures: the door in 91 positions, each with the ring of lights on and off. Only the Metroid and what
 * it does to the room (shadow on the floor, glow) is worked out here. ap: how far the door is open, pr: how much of the ring is lit.
 */
object SpecimenShaders {
    private const val HEADER = "#version 300 es\nprecision highp float;precision highp sampler2DArray;\n"

    private const val COMMON = """#define PI 3.14159265
uniform float ap,pr,dim,flash,chase,clock;uniform vec3 ro;
const vec3 T=vec3(.22,.95,.55);
float ang(vec2 p){return mod(PI/2.-atan(p.y,p.x),2.*PI)/(2.*PI);}
float lit(float a){float s=floor(a*48.);float l=clamp(pr*48.-s,0.,1.);float h=fract(clock*.9-(s+.5)/48.);return max(l,chase*smoothstep(.55,1.,h));}
float hole(vec2 k,float A,float e){float d=-1e3;for(int i=0;i<6;i++){float t=float(i)*PI/3.+.35+A*.9;d=max(d,dot(k,vec2(cos(t),sin(t)))-A);}d=max(d,length(k)-.9);return A<.02?0.:smoothstep(e,-e,d);}
"""

    const val ROOM_VERTEX = HEADER + "void main(){gl_Position=vec4(vec2(gl_VertexID&1,gl_VertexID>>1)*4.-1.,0,1);}"

    /** L, U: the door with the ring lit and dark; FL, FU: the whole room, fewer positions */
    const val ROOM_FRAGMENT = HEADER + COMMON + """
out vec4 o;uniform sampler2DArray L,U,FL,FU;uniform vec3 uu,vw,ww,mp;uniform float zz,mv;uniform vec4 crop;uniform vec2 res;
vec3 at(sampler2DArray S,vec2 x,float k,float mx){k=min(k,mx);float a=floor(k);return mix(texture(S,vec3(x,a)).rgb,texture(S,vec3(x,min(a+1.,mx))).rgb,k-a);}
void main(){vec2 f=vec2(gl_FragCoord.x,res.y-gl_FragCoord.y),x=f/res;vec2 uv=(gl_FragCoord.xy-.5*res)/res.y;vec3 rd=normalize(uv.x*uu+uv.y*vw+zz*ww);
 float k=clamp(ap/.92,0.,1.)*90.;vec2 c=(f-crop.xy)/crop.zz;float in1=smoothstep(0.,.07,min(min(c.x,c.y),min(1.-c.x,1.-c.y)));
 vec3 l=at(FL,x,k/15.,6.),d=at(FU,x,k/15.,4.);if(in1>0.){l=mix(l,at(L,c,k,90.),in1);d=mix(d,at(U,c,k,60.),in1);}
 vec2 q=(ro+rd*((.07-ro.z)/rd.z)).xy;float r=length(q),a=ang(q),e=abs(r-.98),m=1.;
if(pr<1.){float s=0.,sw=0.;for(int i=0;i<48;i++){float b=(float(i)+.5)/48.,t=PI/2.-b*2.*PI;vec2 z=q-.98*vec2(cos(t),sin(t));float k=1./(dot(z,z)+.012);s+=k*lit(b);sw+=k;}m=mix(lit(a),s/sw,smoothstep(.04,.06,e));}
 vec3 C=mix(d,l,m);
 vec3 fl=ro+rd*((-1.62-ro.y)/rd.y);if(rd.y<0.&&fl.z>.0&&abs(fl.x)<2.9){vec2 z=fl.xz-mp.xz;C*=1.-mv*.42*exp(-dot(z,z)*1.7)*smoothstep(-.3,.6,mp.z);C+=mv*vec3(.02,.10,.06)*exp(-dot(z,z)*.6)*smoothstep(-.3,.8,mp.z);}
 C*=1.-mv*.16*exp(-mp.z*mp.z*5.)*(1.-.8*hole((ro+rd*((-.13-ro.z)/rd.z)).xy,ap,.02));
 C+=T*flash*(.5*exp(-e*e*160.)+.11*exp(-e*2.2));C*=mix(vec3(.55,.75,1.),vec3(1.),dim)*mix(.5,1.,dim);
 o=vec4(C,1);}
"""

    const val CREATURE_VERTEX = HEADER + """
layout(location=0) in vec3 p;layout(location=1) in vec3 n;layout(location=2) in vec2 a;layout(location=3) in vec2 b;layout(location=4) in vec2 e;layout(location=5) in vec2 d;layout(location=6) in vec4 w;layout(location=7) in float w4;
uniform mat4 VP_,B[5];out vec3 N,Wp;out vec2 uv0,uv1,uv2,uv3;void main(){mat4 M=B[0]*w.x+B[1]*w.y+B[2]*w.z+B[3]*w.w+B[4]*w4;Wp=(M*vec4(p,1)).xyz;N=mat3(M)*n;uv0=a;uv1=b;uv2=e;uv3=d;gl_Position=VP_*vec4(Wp,1);}
"""

    private const val LIGHT = COMMON + """
in vec3 N,Wp;in vec2 uv0,uv1,uv2,uv3;vec2 env;uniform vec3 U_,V_;uniform float vis;out vec4 o;uniform sampler2D t0,t1,t2,t3,t4,t5,t6,t7;
float ggx(vec3 n,vec3 v,vec3 l,float r){vec3 h=normalize(v+l);float a=r*r,nh=max(dot(n,h),0.),d=nh*nh*(a*a-1.)+1.;return a*a/(PI*d*d)*max(dot(n,l),0.)*.25/max(.1,dot(l,h));}
vec3 tm(vec3 c){c*=1.25;c=(c*(2.51*c+.03))/(c*(2.43*c+.59)+.14);return pow(clamp(c,0.,1.),vec3(1./2.2));}
float through(vec3 p,vec3 l){float z=(-.13-p.z)/(l.z-p.z);return z<0.||z>1.?1.:hole(mix(p,l,z).xy,ap,.16);}
vec3 light(vec3 p,vec3 n,vec3 v,vec3 al,float rg,float wr){vec3 c=vec3(0),df=al/PI;float f0=.04;
 vec3 l=vec3(-1.1,1.55,3.2)-p;float d=length(l);l/=d;c+=vec3(.6,.8,1.)*7./(d*d+1.)*through(p,vec3(-1.1,1.55,3.2))*(df*max((dot(n,l)+wr)/(1.+wr),0.)+f0*ggx(n,v,l,rg));
 l=normalize(vec3(.7,.5,.5));c+=vec3(.35,.6,.9)*.3*smoothstep(-1.,.5,p.z)*(df*max(dot(n,l),0.)+f0*ggx(n,v,l,rg));
 c+=mix(vec3(.03,.05,.06),vec3(.11,.17,.21),n.y*.5+.5)*.75*(al+f0*(.8+.8*pow(1.-max(dot(n,v),0.),4.)));
 vec3 s=vec3(0);for(int i=0;i<16;i++){float a=float(i)*PI/8.+.13;vec3 q=vec3(cos(a)*.98,sin(a)*.98,.13),e=q-p;float l2=dot(e,e);s+=lit(ang(q.xy))*max((dot(n,e)/sqrt(l2)+wr)/(1.+wr),0.)/(l2+.06);}c+=s*.064*T*(al*.6+.05);
 vec3 B=vec3(.45,1.,.68)*34.;l=vec3(0.,.3,-2.6)-p;d=length(l);l/=d;c+=B/(d*d+1.)*through(p,vec3(0.,.3,-2.6))*(df*max((dot(n,l)+wr)/(1.+wr),0.)+f0*ggx(n,v,l,max(rg,.25)));
 c+=B*.004*pow(1.-max(dot(n,v),0.),3.)*max(dot(n,l)*.5+.5,0.);return c*(1.+flash*.5);}
"""

    private const val BLENDED = """float F=pow(1.-max(dot(n,v),0.),3.),aa=clamp(max(a.a,.35)*.72+F*.5,0.,1.);c+=al*(.05+.5*F)*vec3(.6,1.5,1.1);c+=em*.45/aa;c=mix(c,vec3(.02,.15,.11),fog);aa*=A;o=vec4(tm(c)*aa,aa);"""
    private const val SOLID = """c+=em*.8;c=mix(c,vec3(.015,.11,.085),fog);o=vec4(tm(c)*A,A);"""

    /** material: its number, which is part of the name of its function in `glsl` (Creatures.h) */
    fun creatureFragment(material: Int, glsl: String, blended: Boolean) = HEADER + LIGHT + glsl + """
void main(){vec3 n=normalize(N),v=normalize(ro-Wp);env=vec2(dot(n,U_),-dot(n,V_))*.5+.5;
float A=vis;if(Wp.z<-.13){vec3 d=Wp-ro;A*=hole((ro+d*((-.13-ro.z)/d.z)).xy,ap,.004);}else if(Wp.z<.05&&length(Wp.xy)>1.)A=0.;if(A<=.002)discard;
 vec4 a=surf$material(vec4(1)),b=surf$material(vec4(0,0,0,1));vec3 al=pow(max(a.rgb-b.rgb,0.),vec3(2.2)),em=pow(clamp(b.rgb,0.,1.),vec3(2.2));
 vec3 dx=dFdx(Wp),dy=dFdy(Wp);float L=dot(a.rgb,vec3(.33));vec3 gr=dFdx(L)*cross(dy,n)+dFdy(L)*cross(n,dx);float dt=dot(dx,cross(dy,n));gr*=sign(dt)/max(abs(dt),1e-9);float gm=length(gr);n=normalize(n-gr*min(.012,.45/max(gm,1e-5)));if(dot(n,v)<0.)n=normalize(n-v*dot(n,v)*1.02);
 vec3 c=light(Wp,n,v,al,${if (blended) ".16,.55" else ".42,.18"})+al*.16*(.6+.4*n.y);float fog=.62*smoothstep(-.1,-2.2,Wp.z);
${if (blended) BLENDED else SOLID}}
"""

    const val DUST_VERTEX = HEADER + """
uniform float clock,puff;uniform vec2 ctr;out float a;float h(float n){return fract(sin(n*91.7)*4371.3);}void main(){float i=float(gl_VertexID);float z=.4+h(i+3.)*1.6;vec2 p=vec2(h(i)*1.35-.35,h(i+7.)*2.2-1.1);p.x+=.05*sin(clock*.21*z+i);p.y=mod(p.y+clock*.011*z+1.1,2.2)-1.1;vec2 d=p-ctr;p+=puff*d*.22/(dot(d,d)*6.+.5);gl_Position=vec4(p,0,1);gl_PointSize=(2.+9.*pow(h(i+1.),5.))*z;a=(.12+.4*h(i+2.))*(.7+.3*sin(clock*1.3+i*2.));}
"""

    const val DUST_FRAGMENT = HEADER + """
in float a;uniform float dim;out vec4 o;void main(){float r=length(gl_PointCoord-.5)*2.;float k=a*smoothstep(1.,0.,r)*dim;o=vec4(vec3(.72,1.,.88)*k,0.);}
"""
}
