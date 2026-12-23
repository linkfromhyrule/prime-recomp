// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.ui.specimen

/**
 * Prime Recomp: the shaders of the Skyward screen, from design/enemy/skyward.html (change them there first: it runs in a browser).
 *
 * The gate is finished pictures (91 positions of its opening, the ring lit; one with the ring dark, for the closed gate). Ridley is
 * only ever drawn inside the opening. ap: how far the gate is open, pr: how much of the ring is lit.
 */
object SkywardShaders {
    private const val HEADER = "#version 300 es\nprecision highp float;precision highp sampler2DArray;\n"

    private const val COMMON = """
#define PI 3.14159265
uniform float ap,pr,dim,flash,clock;uniform vec3 ro;const vec3 T=vec3(1.,.62,.24);
float ang(vec2 p){return mod(PI/2.-atan(p.y,p.x),2.*PI)/(2.*PI);}
float lit(float a){return clamp(pr*64.-floor(a*64.),0.,1.);}
float hole(vec2 k,float A,float e){float d=-1e3;for(int i=0;i<6;i++){float t=float(i)*PI/3.+.35+A*.9;d=max(d,dot(k,vec2(cos(t),sin(t)))-A);}d=max(d,length(k)-.885);return A<.02?0.:smoothstep(e,-e,d);}"""

    const val ROOM_VERTEX = HEADER + "void main(){gl_Position=vec4(vec2(gl_VertexID&1,gl_VertexID>>1)*4.-1.,0,1);}"

    /** L, U: the gate with the ring lit and dark; FL, FU: the whole picture, fewer positions */
    const val ROOM_FRAGMENT = HEADER + COMMON + """
out vec4 o;uniform sampler2DArray L,U,FL,FU;uniform vec3 uu,vw,ww;uniform float zz,shade;uniform vec4 crop;uniform vec2 res;
vec3 at(sampler2DArray S,vec2 x,float k,float mx){k=min(k,mx);float a=floor(k);return mix(texture(S,vec3(x,a)).rgb,texture(S,vec3(x,min(a+1.,mx))).rgb,k-a);}
void main(){vec2 f=vec2(gl_FragCoord.x,res.y-gl_FragCoord.y),x=f/res;vec2 uv=(gl_FragCoord.xy-.5*res)/res.y;vec3 rd=normalize(uv.x*uu+uv.y*vw+zz*ww);
 float k=clamp(ap/.92,0.,1.)*90.;vec2 c=(f-crop.xy)/crop.zz;float in1=smoothstep(0.,.07,min(min(c.x,c.y),min(1.-c.x,1.-c.y)));
 vec3 l=at(FL,x,k/15.,6.);if(in1>0.)l=mix(l,at(L,c,k,90.),in1);vec3 C=l;
 vec2 q=(ro+rd*((.07-ro.z)/rd.z)).xy;float r=length(q),a=ang(q),e=abs(r-.98);
 if(pr<1.){vec3 d=at(FU,x,0.,0.);if(in1>0.)d=mix(d,at(U,c,0.,0.),in1);float s=0.,sw=0.;for(int i=0;i<64;i++){float b=(float(i)+.5)/64.,t=PI/2.-b*2.*PI;vec2 z=q-.98*vec2(cos(t),sin(t));float k=1./(dot(z,z)+.012);s+=k*lit(b);sw+=k;}C=mix(d,l,mix(lit(a),s/sw,smoothstep(.04,.06,e)));}
 float in2=hole((ro+rd*((-.13-ro.z)/rd.z)).xy,ap,.004);
 C*=1.-shade*.45*(1.-in2)*smoothstep(1.8,.9,r)*smoothstep(.03,.2,e);C*=1.-shade*.25*in2;
 C+=T*flash*(.5*exp(-e*e*160.)+.11*exp(-e*2.2));C*=mix(vec3(.7,.8,1.),vec3(1.),dim)*mix(.5,1.,dim);o=vec4(C,1);}"""

    /** bones: how many the creature has (three rows of B each) */
    fun creatureVertex(bones: Int) = HEADER + """layout(location=0) in vec3 p;layout(location=1) in vec3 n;layout(location=2) in vec2 a;layout(location=3) in vec2 b;layout(location=4) in vec2 e;layout(location=5) in vec2 d;layout(location=6) in vec3 w;
uniform mat4 VP_,G;uniform vec4 B[${3 * bones}];out vec3 N,Wp;out vec2 uv0,uv1,uv2,uv3;vec3 T(int i,vec4 v){return vec3(dot(B[i*3],v),dot(B[i*3+1],v),dot(B[i*3+2],v));}
void main(){int x=int(w.x+.5),y=int(w.y+.5);Wp=(G*vec4(mix(T(y,vec4(p,1)),T(x,vec4(p,1)),w.z),1)).xyz;N=mat3(G)*mix(T(y,vec4(n,0)),T(x,vec4(n,0)),w.z);uv0=a;uv1=b;uv2=e;uv3=d;gl_Position=VP_*vec4(Wp,1);}"""

    private const val WING =
        """float bk=.55+.45*abs(dot(n,sn));vec3 c=(vec3(.42,.045,.012)*.5+pow(em,vec3(.5))*vec3(1.,.24,.06)*.9)*bk/.72+T*near*rm*.12;float aa=mix(.78,.94,near);c=mix(c,vec3(.3,.16,.1),haze);aa*=A;o=vec4(tm(c)*aa,aa);"""
    private const val BODY =
        """vec3 c=al*(.07+.62*q*vec3(1.,.72,.5)+near*T*.35*max(n.z*.6+.4,0.))+vec3(1.,.5,.22)*rm*.09+em*.5;c=mix(c,vec3(.3,.16,.1),haze);o=vec4(tm(c)*A,A);"""

    /** material: its number, which is part of the name of its function in `glsl` (Creatures.h) */
    fun creatureFragment(material: Int, m: Creature.Material) = HEADER + COMMON +
            """in vec3 N,Wp;in vec2 uv0,uv1,uv2,uv3;vec2 env;uniform vec3 U_,V_;uniform float vis;out vec4 o;uniform sampler2D t0,t1,t2,t3,t4,t5,t6,t7;${m.glsl}
 vec3 tm(vec3 c){c*=1.25;c=(c*(2.51*c+.03))/(c*(2.43*c+.59)+.14);return pow(clamp(c,0.,1.),vec3(1./2.2));}
 void main(){vec3 n=normalize(N),v=normalize(ro-Wp);env=vec2(dot(n,U_),-dot(n,V_))*.5+.5;vec3 d=Wp-ro;float A=hole((ro+d*((-.13-ro.z)/d.z)).xy,ap,.004)*smoothstep(.883,.875,length((ro+d*((.08-ro.z)/d.z)).xy));A*=vis;if(A<=.002)discard;
 vec4 a=surf$material(vec4(1)),b=surf$material(vec4(0,0,0,1));${if (m.isCutOut) "if(a.a<.25)discard;" else ""}vec3 al=pow(max(a.rgb-b.rgb,0.),vec3(2.2)),em=pow(clamp(b.rgb,0.,1.),vec3(2.2));if(dot(n,v)<0.)n=normalize(n-v*dot(n,v)*1.02);
 vec3 sn=normalize(vec3(-.55,.5,.35));float q=max(dot(n,sn),0.),rm=pow(1.-max(dot(n,v),0.),2.5),near=smoothstep(-5.,-1.,Wp.z),haze=.1+.5*smoothstep(-6.,-19.,Wp.z);
 ${if (m.isBlended) WING else BODY}}"""

    const val MOTE_VERTEX = HEADER +
            """uniform float clock;out float a;float h(float n){return fract(sin(n*91.7)*4371.3);}void main(){float i=float(gl_VertexID);float z=.4+h(i+3.)*1.6;vec2 p=vec2(h(i)*1.35-.35,h(i+7.)*2.2-1.1);p.x+=.05*sin(clock*.21*z+i);p.y=mod(p.y+clock*.011*z+1.1,2.2)-1.1;gl_Position=vec4(p,0,1);gl_PointSize=(2.+9.*pow(h(i+1.),5.))*z;a=(.12+.4*h(i+2.))*(.7+.3*sin(clock*1.3+i*2.));}"""

    const val MOTE_FRAGMENT = HEADER +
            """in float a;uniform float dim;out vec4 o;void main(){float r=length(gl_PointCoord-.5)*2.;float k=a*smoothstep(1.,0.,r)*dim;o=vec4(vec3(1.,.88,.72)*k,0.);}"""
}
