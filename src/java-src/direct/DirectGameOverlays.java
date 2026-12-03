import mcrtx.bridge.DirectBridge;
import mcrtx.bridge.McrtxSettings;
import mcrtx.render.DirectRenderer;
import mcrtx.render.DirectTransforms;
import net.minecraft.client.Minecraft;
import java.util.ArrayList;

/**
 * Main's gameplay overlays for the direct renderer: the block outline styles, the light level
 * (mob spawn) overlay and the light of a held torch.
 */
final class DirectGameOverlays {
    private DirectGameOverlays() { }

    private static void box(ArrayList<float[]> quads,float x0,float y0,float z0,float x1,float y1,float z1){
        quads.add(new float[]{x0,y0,z0, x1,y0,z0, x1,y0,z1, x0,y0,z1});quads.add(new float[]{x0,y1,z1, x1,y1,z1, x1,y1,z0, x0,y1,z0});
        quads.add(new float[]{x0,y0,z0, x0,y1,z0, x1,y1,z0, x1,y0,z0});quads.add(new float[]{x1,y0,z1, x1,y1,z1, x0,y1,z1, x0,y0,z1});
        quads.add(new float[]{x0,y0,z1, x0,y1,z1, x0,y1,z0, x0,y0,z0});quads.add(new float[]{x1,y0,z0, x1,y1,z0, x1,y1,z1, x1,y0,z1});
    }
    private static DirectRenderer.Mesh mesh(ArrayList<float[]> quads,int[] quadColors){
        float[] vertices=new float[quads.size()*20];int[] colors=new int[quads.size()*4];
        for(int q=0;q<quads.size();++q)for(int corner=0;corner<4;++corner){
            System.arraycopy(quads.get(q),corner*3,vertices,(q*4+corner)*5,3);
            colors[q*4+corner]=quadColors==null?0xffffffff:quadColors[q];
        }
        return new DirectRenderer.Mesh(vertices,colors,DirectGameGeometry.triangles(7,colors.length));
    }

    // ---- Block outline ---------------------------------------------------------------------

    private static final Object OUTLINE_OWNER=new Object();
    /** Main's glow white and its RGB cycle, a colour every 180 ms. */
    private static final float[][] GLOW={{1,1,1},{1,.2f,.2f},{1,.7f,.15f},{.25f,1,.25f},{.2f,1,1},{.3f,.45f,1},{1,.2f,1}};
    private static final long[] glowMaterials=new long[GLOW.length];
    private static long glowEpoch=-1;private static int glowIntensity=-1;

    /** The targeted block's outline in the menu's style; false leaves vanilla's to be drawn. */
    static boolean outline(Minecraft game){
        if(!McrtxSettings.BLOCK_OUTLINE.on())return false;
        vf hit=game.y;fd world=game.f;
        if(hit==null||world==null||hit.a!=jg.a)return true;
        int id=world.a(hit.b,hit.c,hit.d);
        if(id<=0||id>=uu.m.length||uu.m[id]==null)return true;
        uu block=uu.m[id];block.a((xp)world,hit.b,hit.c,hit.d);
        eq bounds=block.f(world,hit.b,hit.c,hit.d);
        double x0,y0,z0,x1,y1,z1;
        if(bounds!=null){x0=bounds.a;y0=bounds.b;z0=bounds.c;x1=bounds.d;y1=bounds.e;z1=bounds.f;}
        else{x0=hit.b+block.bs;y0=hit.c+block.bt;z0=hit.d+block.bu;x1=hit.b+block.bv;y1=hit.c+block.bw;z1=hit.d+block.bx;}
        // Main's styles: how far the outline stands off the block, its opacity, half its edges' thickness.
        int style=McrtxSettings.blockOutlineStyle();
        float inflate=style==1?.006f:style==2?.010f:.004f,alpha=style==1?.55f:style==2?.22f:.30f;
        float edge=style==1?.018f:style==5?.0025f:.010f;
        boolean filled=style==2,glow=style==3||style==4;
        // Relative to the box's corner: the same mesh for every block of the shape.
        float sx=(float)(x1-x0)+2*inflate,sy=(float)(y1-y0)+2*inflate,sz=(float)(z1-z0)+2*inflate;
        ArrayList<float[]> quads=new ArrayList<float[]>();
        if(filled)box(quads,0,0,0,sx,sy,sz);
        else for(int a=0;a<2;++a)for(int b=0;b<2;++b){
            float ya=a*sy,zb=b*sz,xa=a*sx,yb=b*sy,zc=b*sz;
            box(quads,0,ya-edge,zb-edge,sx,ya+edge,zb+edge);       // along X
            box(quads,xa-edge,0,zc-edge,xa+edge,sy,zc+edge);       // along Y
            box(quads,xa-edge,yb-edge,0,xa+edge,yb+edge,sz);       // along Z
        }
        DirectRenderer.Mesh shape=mesh(quads,null);
        boolean texture=DirectRenderer.textureEnabled,cull=DirectRenderer.cullEnabled,blend=DirectRenderer.blendEnabled;
        DirectRenderer.layer=0;DirectRenderer.textureEnabled=false;DirectRenderer.cullEnabled=false;
        DirectTransforms.select(5888);DirectTransforms.push();
        try{
            if(glow){
                // A traced, emissive frame: it lights what is around it.
                int intensity=McrtxSettings.BLOCK_OUTLINE_INTENSITY.get();
                if(glowEpoch!=DirectRenderer.epoch()||glowIntensity!=intensity){
                    boolean fresh=glowEpoch!=DirectRenderer.epoch();glowEpoch=DirectRenderer.epoch();glowIntensity=intensity;
                    for(int i=0;i<GLOW.length;++i){
                        if(fresh)glowMaterials[i]=DirectRenderer.allocateId();
                        float scale=intensity/100f;
                        DirectRenderer.writeMaterial(glowMaterials[i],0,0,GLOW[i][0]*scale,GLOW[i][1]*scale,GLOW[i][2]*scale);
                    }
                }
                int colour=style==4?1+(int)(System.currentTimeMillis()/180%(GLOW.length-1)):0;
                DirectTransforms.loadIdentity();
                DirectTransforms.translate(x0-inflate-DirectRenderer.floatingOrigin[0],y0-inflate-DirectRenderer.floatingOrigin[1],z0-inflate-DirectRenderer.floatingOrigin[2]);
                DirectRenderer.blendEnabled=false;DirectRenderer.color(GLOW[colour][0],GLOW[colour][1],GLOW[colour][2]);
                DirectRenderer.materialOverride=glowMaterials[colour];
                DirectRenderer.beginEntity(OUTLINE_OWNER,true);
                try{DirectRenderer.drawGenerated(shape,false,false);}finally{DirectRenderer.endEntity();DirectRenderer.materialOverride=0;}
            }else{
                // Vanilla's own kind: a dark, blended overlay in front of the block.
                DirectTransforms.translate(x0-inflate-DirectGameWorld.originX,y0-inflate-DirectGameWorld.originY,z0-inflate-DirectGameWorld.originZ);
                DirectRenderer.blendEnabled=true;DirectRenderer.blend(770,771);DirectRenderer.color(0,0,0,alpha);DirectRenderer.depthMask(false);
                try{DirectRenderer.drawGenerated(shape,false,false);}finally{DirectRenderer.depthMask(true);}
            }
        }finally{
            DirectTransforms.pop();
            DirectRenderer.textureEnabled=texture;DirectRenderer.cullEnabled=cull;DirectRenderer.blendEnabled=blend;DirectRenderer.color=0xffffffff;
        }
        return true;
    }

    // ---- Light level overlay ---------------------------------------------------------------

    private static final int RADIUS_HORIZONTAL=24,RADIUS_VERTICAL=9,MAX_MARKERS=8192;
    private static DirectRenderer.Mesh markers;
    private static int markerX,markerY,markerZ,markerAge;private static long markerEpoch=-1;

    /** A cross on every block a mob can spawn on: red where it is dark in daylight too, yellow where only at night. */
    static void lightLevels(Minecraft game){
        if(!McrtxSettings.LIGHT_LEVEL_OVERLAY.on()||game.f==null||game.h==null){
            if(markers!=null){markers.dispose();markers=null;}
            return;
        }
        fd world=game.f;
        int px=(int)Math.floor(DirectGameWorld.originX),py=(int)Math.floor(DirectGameWorld.originY),pz=(int)Math.floor(DirectGameWorld.originZ);
        if(markers==null||markerEpoch!=DirectRenderer.epoch()||++markerAge>=10||px!=markerX||py!=markerY||pz!=markerZ){
            if(markers!=null)markers.dispose();
            markerEpoch=DirectRenderer.epoch();markerAge=0;markerX=px;markerY=py;markerZ=pz;
            ArrayList<float[]> quads=new ArrayList<float[]>();ArrayList<Integer> colours=new ArrayList<Integer>();
            scan:for(int dx=-RADIUS_HORIZONTAL;dx<=RADIUS_HORIZONTAL;++dx)for(int dz=-RADIUS_HORIZONTAL;dz<=RADIUS_HORIZONTAL;++dz){
                if(dx*dx+dz*dz>RADIUS_HORIZONTAL*RADIUS_HORIZONTAL)continue;
                for(int dy=-RADIUS_VERTICAL;dy<=RADIUS_VERTICAL;++dy){
                    int x=px+dx,y=py+dy,z=pz+dz;
                    if(y<=1||y>=126)continue;
                    // On an opaque cube (not glass, ice or bedrock), in a block that is neither one nor a liquid, under no cube.
                    int below=world.a(x,y-1,z);
                    if(below<=0||below>=uu.m.length||below==20||below==79||below==7||uu.m[below]==null||!uu.m[below].d())continue;
                    int here=world.a(x,y,z);
                    if(here!=0){
                        if(here>=uu.m.length||uu.m[here]!=null&&uu.m[here].d())continue;
                        ln material=world.f(x,y,z);if(material!=null&&material.d())continue;
                    }
                    int above=world.a(x,y+1,z);
                    if(above>0&&above<uu.m.length&&uu.m[above]!=null&&uu.m[above].d())continue;
                    if(world.a(eb.b,x,y,z)>7)continue;
                    int colour=world.a(eb.a,x,y,z)<=7?0xffff2a2a:0xffffd42a;
                    float fx=dx,fy=dy+.02f,fz=dz,a=.22f,b=.78f,w=.06f;
                    quads.add(new float[]{fx+a-w,fy,fz+a+w, fx+a+w,fy,fz+a-w, fx+b+w,fy,fz+b-w, fx+b-w,fy,fz+b+w});colours.add(colour);
                    quads.add(new float[]{fx+a-w,fy,fz+b-w, fx+a+w,fy,fz+b+w, fx+b+w,fy,fz+a+w, fx+b-w,fy,fz+a-w});colours.add(colour);
                    if(colours.size()>=MAX_MARKERS*2)break scan;
                }
            }
            int[] quadColours=new int[colours.size()];for(int i=0;i<quadColours.length;++i)quadColours[i]=colours.get(i);
            markers=mesh(quads,quadColours);
        }
        boolean texture=DirectRenderer.textureEnabled,cull=DirectRenderer.cullEnabled,blend=DirectRenderer.blendEnabled;
        DirectRenderer.layer=0;DirectRenderer.textureEnabled=false;DirectRenderer.cullEnabled=false;DirectRenderer.blendEnabled=false;DirectRenderer.color=0xffffffff;
        DirectTransforms.select(5888);DirectTransforms.push();
        DirectTransforms.translate(markerX-DirectGameWorld.originX,markerY-DirectGameWorld.originY,markerZ-DirectGameWorld.originZ);
        try{DirectRenderer.draw(markers,true,true,false);}
        finally{DirectTransforms.pop();DirectRenderer.textureEnabled=texture;DirectRenderer.cullEnabled=cull;DirectRenderer.blendEnabled=blend;}
    }

    // ---- Held torch lights -----------------------------------------------------------------

    /** Renderer control 10: an entity's torch light (value: the entity's id) as "x,y,z,r,g,b" about the floating origin; no text removes it. */
    private static final int CONTROL_HELD_LIGHT=10,MAX_HELD_LIGHTS=32;
    private static final java.util.HashMap<Integer,String> heldLights=new java.util.HashMap<Integer,String>();

    /** The light of the torch, redstone torch or lava bucket in each player's hand, and of one dropped on the ground. */
    static void heldLights(Minecraft game,float partial){
        java.util.HashSet<Integer> held=new java.util.HashSet<Integer>();
        // fd.b: the world's loaded entities (fd.e is its weather effects).
        if(McrtxSettings.HELD_TORCH_LIGHTS.on()&&game.f!=null)for(Object value:new ArrayList<Object>(game.f.b)){
            if(held.size()>=MAX_HELD_LIGHTS)break;
            if(value instanceof hl){
                // A dropped item: the light a little above where it lies.
                hl dropped=(hl)value;float[] glow=radiance(dropped.a==null?-1:dropped.a.c);
                if(glow==null)continue;
                String next=(float)(dropped.aM-DirectRenderer.floatingOrigin[0])+","+(float)(dropped.aN+.3-DirectRenderer.floatingOrigin[1])+","
                    +(float)(dropped.aO-DirectRenderer.floatingOrigin[2])+","+glow[0]+","+glow[1]+","+glow[2];
                held.add(dropped.aD);
                if(!next.equals(heldLights.get(dropped.aD))&&DirectBridge.control(CONTROL_HELD_LIGHT,dropped.aD,0,0,next))heldLights.put(dropped.aD,next);
                continue;
            }
            if(!(value instanceof gs))continue;
            gs player=(gs)value;iz item=player.c==null?null:player.c.b();int id=item==null?-1:item.c;
            float[] radiance=radiance(id);
            if(radiance==null)continue;
            double yaw=Math.toRadians(player.aU+(player.aS-player.aU)*partial);
            double forwardX=-Math.sin(yaw),forwardZ=Math.cos(yaw),rightX=-Math.cos(yaw),rightZ=-Math.sin(yaw);
            // The local player's position is its eye's, another player's its feet's.
            double x=player.bl+(player.aM-player.bl)*partial,y=player.bm+(player.aN-player.bm)*partial+(player==game.h?-.15:1.3),z=player.bn+(player.aO-player.bn)*partial;
            String next=(float)(x+forwardX*.35+rightX*.25-DirectRenderer.floatingOrigin[0])+","+(float)(y-DirectRenderer.floatingOrigin[1])+","
                +(float)(z+forwardZ*.35+rightZ*.25-DirectRenderer.floatingOrigin[2])+","+radiance[0]+","+radiance[1]+","+radiance[2];
            held.add(player.aD);
            if(!next.equals(heldLights.get(player.aD))&&DirectBridge.control(CONTROL_HELD_LIGHT,player.aD,0,0,next))heldLights.put(player.aD,next);
        }
        for(java.util.Iterator<Integer> it=heldLights.keySet().iterator();it.hasNext();){
            int id=it.next();
            if(!held.contains(id)&&DirectBridge.control(CONTROL_HELD_LIGHT,id,0,0,null))it.remove();
        }
    }
    /** The placed torch's and redstone torch's light (terrain_pipeline.cpp); lava's as a torch's, redder. */
    private static float[] radiance(int item){
        return item==50?new float[]{200,110,44}:item==75||item==76?new float[]{40,1,.4f}:item==327?new float[]{200,70,20}:null;
    }
    static void noHeldLights(){
        for(java.util.Iterator<Integer> it=heldLights.keySet().iterator();it.hasNext();)
            if(DirectBridge.control(CONTROL_HELD_LIGHT,it.next(),0,0,null))it.remove();
    }
    /** The renderer restarted: it holds no light. */
    static void reset(){heldLights.clear();}
}
