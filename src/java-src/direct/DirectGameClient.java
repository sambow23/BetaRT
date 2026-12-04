import net.minecraft.client.Minecraft;
import mcrtx.bridge.DirectBridge;
import mcrtx.render.DirectRenderer;
import mcrtx.render.DirectTransforms;
import org.lwjgl.opengl.Display;
import java.io.File;
import java.text.SimpleDateFormat;
import java.util.Date;

/** Explicit direct-rendering frame lifecycle; gameplay and GUI calculations stay in Java. */
public final class DirectGameClient {
    private DirectGameClient() { }
    /** The settings menu's FOV in place of vanilla's 70; vanilla's own changes (under water) scale with it. */
    public static float adjustFov(float vanilla){return vanilla*mcrtx.bridge.McrtxSettings.GAMEPLAY_FOV.get()/70;}

    private static long metricsAt;
    private static long[] metrics=new long[4];
    private static String frameRates="Direct Remix";
    private static void frameRates(Minecraft game){
        long now=System.nanoTime();
        if(now-metricsAt>=1_000_000_000L){
            long[] current=DirectBridge.counts();double seconds=(now-metricsAt)/1e9;
            if(metricsAt!=0){
                long fresh=current[1]-metrics[1],total=current[2]-metrics[2];
                frameRates="Java "+Math.round((current[0]-metrics[0])/seconds)+" fps / Remix fresh "+Math.round(fresh/seconds)+" fps ("+Math.round((total-fresh)/seconds)+" redraws/s)";
            }
            metrics=current;metricsAt=now;
        }
        game.K=frameRates;
    }
    public static void starting(Minecraft game){
        if(Minecraft.af==null)Minecraft.af=new File(System.getProperty("user.dir"));
    }
    public static void failed(Minecraft game){
        game.J=false;
        try{game.d();}catch(Throwable cleanup){cleanup.printStackTrace();Display.destroy();}
    }
    public static void started(Minecraft game){mcrtx.bridge.VrController.game=game;metricsAt=0;frameRates="Direct Remix";DirectGameWorld.reset();DirectGameOverlays.reset();game.m=null;game.z.g=false;game.z.k=false;screen(game);McrtxSettingsCategories.applySavedSettings();}
    public static void screen(Minecraft game){DirectBridge.control(3,game.r!=null?1:0,0,0,null);}
    /**
     * VR (after the first-person hand, ItemRenderer.a(F)): the player's arm again for the
     * left controller. In grip space (meters before the hand size): the fist at the grip,
     * the arm back along +z, its outside to the left. Vanilla draws its map-holding left
     * hand with the right arm too.
     */
    public static void vrLeftHand(){
        Minecraft game=mcrtx.bridge.VrController.game;
        if(!mcrtx.bridge.VrController.active()||game==null||game.h==null)return;
        if(!DirectRenderer.beginLeftHand())return;
        DirectTransforms.push();DirectTransforms.loadIdentity();
        DirectTransforms.translate(0f,0f,-.1f);
        DirectTransforms.rotate(-90f,1f,0f,0f);
        DirectTransforms.translate(.375f,-.75f,0f);
        mcrtx.render.DirectTextures.bind(3553,game.p.a(game.h.bA,game.h.q_()));
        ((ds)th.a.a(game.h)).b();
        DirectTransforms.pop();
        DirectRenderer.endLeftHand();
    }
    // VR: the first-person hand is always the arm; what it holds is drawn in the arm's
    // hand (ds.b, the arm, then vrHeldItem) as the third person draws it.
    private static ra vrHandRenderer;
    private static iz vrHeld;
    public static void vrHandBegin(ra renderer){
        vrHandRenderer=null;vrHeld=null;
        if(!mcrtx.bridge.VrController.active())return;
        vrHandRenderer=renderer;vrHeld=renderer.b;renderer.b=null;
    }
    public static void vrHandEnd(ra renderer){
        if(vrHandRenderer==renderer)renderer.b=vrHeld;
        vrHandRenderer=null;vrHeld=null;
    }
    public static void vrHeldItem(ds arm){
        iz item=vrHeld;ra renderer=vrHandRenderer;
        Minecraft game=mcrtx.bridge.VrController.game;
        if(item==null||renderer==null||game==null||game.h==null)return;
        DirectTransforms.push();
        arm.a.d.c(.0625f);
        DirectTransforms.translate(-.0625f,.4375f,.0625f);
        if(item.c<256&&uu.m[item.c]!=null&&cv.a(uu.m[item.c].b())){
            float f=.5f*.75f;
            DirectTransforms.translate(0f,.1875f,-.3125f);
            DirectTransforms.rotate(20f,1f,0f,0f);DirectTransforms.rotate(45f,0f,1f,0f);
            DirectTransforms.scale(f,-f,f);
        }else if(gm.c[item.c]!=null&&gm.c[item.c].b()){
            float f=.625f;
            if(gm.c[item.c].c()){DirectTransforms.rotate(180f,0f,0f,1f);DirectTransforms.translate(0f,-.125f,0f);}
            DirectTransforms.translate(0f,.1875f,0f);
            DirectTransforms.scale(f,-f,f);
            DirectTransforms.rotate(-100f,1f,0f,0f);DirectTransforms.rotate(45f,0f,1f,0f);
        }else{
            float f=.375f;
            DirectTransforms.translate(.25f,.1875f,-.1875f);
            DirectTransforms.scale(f,f,f);
            DirectTransforms.rotate(60f,0f,0f,1f);DirectTransforms.rotate(-90f,1f,0f,0f);DirectTransforms.rotate(20f,0f,0f,1f);
        }
        renderer.a(game.h,item);
        DirectTransforms.pop();
    }
    public static void begin(px renderer){
        Minecraft game=renderer.j;Display.poll();frameRates(game);
        int w=Display.getWidth(),h=Display.getHeight();
        if(game.d!=w||game.e!=h)game.a(w,h);
        game.z.g=false;game.z.k=false;
        DirectRenderer.beginFrame(w,h);
    }
    public static void end(Minecraft game){settingsHotkey(game);if(game.f==null)DirectGameOverlays.noHeldLights();DirectRenderer.present();}
    private static boolean settingsHotkeyHeld,lightLevelHotkeyHeld;
    /** Alt+B, main's: the settings menu, over the game, the main menu, the pause menu or the options. */
    private static void settingsHotkey(Minecraft game){
        boolean held=(org.lwjgl.input.Keyboard.isKeyDown(56)||org.lwjgl.input.Keyboard.isKeyDown(184))&&org.lwjgl.input.Keyboard.isKeyDown(48);
        if(held&&!settingsHotkeyHeld){
            if(game.r instanceof McrtxQuickSettingsScreen)game.a(((McrtxQuickSettingsScreen)game.r).getParentScreen());
            else if(game.r==null||game.r.getClass().getName().equals("fu")||game.r.getClass().getName().equals("gc")||game.r.getClass().getName().equals("oz"))
                game.a(new McrtxQuickSettingsScreen(game.r));
        }
        settingsHotkeyHeld=held;
        // F7, main's: the light level overlay.
        boolean f7=org.lwjgl.input.Keyboard.isKeyDown(65);
        if(f7&&!lightLevelHotkeyHeld&&game.r==null&&game.f!=null)mcrtx.bridge.McrtxSettings.LIGHT_LEVEL_OVERLAY.cycle(1);
        lightLevelHotkeyHeld=f7;
    }
    public static void releaseMouse(vy mouse){
        org.lwjgl.input.Mouse.setGrabbed(false);
        org.lwjgl.input.Mouse.setCursorPosition(Display.getWidth()/2,Display.getHeight()/2);
    }
    public static void clear(int mask){
        if((mask&16384)!=0)DirectRenderer.beginFrame(Display.getWidth(),Display.getHeight());
    }
    public static String deviceString(int field){return "Remix Vulkan (direct unlit renderer)";}
    public static String screenshot(File directory,int width,int height){
        try{
            File folder=new File(directory,"screenshots");if(!folder.isDirectory()&&!folder.mkdirs())return "Cannot create screenshots directory";
            String name=new SimpleDateFormat("yyyy-MM-dd_HH.mm.ss.SSS").format(new Date());
            File file=new File(folder,name+".png");
            return DirectBridge.control(6,0,0,0,file.getAbsolutePath())?"Screenshot queued: "+file.getName():"Screenshot request failed";
        }catch(Exception error){return "Screenshot failed: "+error.getMessage();}
    }
    /** Vanilla's fog as px.h(F) (colour) and px.a(IF) (mode and distances) set it, and the sky's time and weather. */
    private static void atmosphere(px renderer,Minecraft game,ls camera,float partial){
        renderer.h(partial); // Fog colour into px.g/h/i; its glClearColor is discarded.
        int mode;float start=0,end=0,density=0;
        if(renderer.D||camera.a(ln.g)){mode=1;density=.1f;} // In a cloud or water.
        else if(camera.a(ln.h)){mode=1;density=2f;} // Lava.
        else{mode=3;end=renderer.k;start=game.f.t.c?0:renderer.k*.25f;} // The Nether's starts at the eye.
        DirectRenderer.atmosphere(mode,clamp(renderer.g),clamp(renderer.h),clamp(renderer.i),start,end,density,
            clamp(game.f.b(partial)),clamp(game.f.g(partial)),clamp(game.f.f(partial)));
    }
    private static float clamp(float value){return value>=0?Math.min(1,value):0;}
    public static void world(px renderer,float partial,long deadline){
        Minecraft game=renderer.j;if(game.i==null)game.i=game.h;
        mcrtx.bridge.VrController.aim(game); // VR: the right controller aims the picking below.
        renderer.a(partial); // Ray picking remains gameplay-owned.
        mcrtx.bridge.VrController.walkDirection(game); // VR: then the yaw walking takes (head or hand).
        VrMotion.update(game); // VR: the right hand's swings and pushes (motion controls).
        ls camera=game.i;
        DirectGameWorld.originX=camera.bl+(camera.aM-camera.bl)*partial;
        DirectGameWorld.originY=camera.bm+(camera.aN-camera.bm)*partial;
        DirectGameWorld.originZ=camera.bn+(camera.aO-camera.bn)*partial;
        cl provider=game.f.w();if(provider instanceof kx)((kx)provider).d((int)Math.floor(DirectGameWorld.originX/16),(int)Math.floor(DirectGameWorld.originZ/16));
        DirectRenderer.ui=false;DirectRenderer.layer=0;DirectRenderer.depthEnabled=true;
        DirectRenderer.cullEnabled=true;DirectRenderer.blendEnabled=false;DirectRenderer.alphaEnabled=true;
        renderer.a(partial,0); // Vanilla camera collision, bobbing, hurt, sleeping and third person.
        boolean numos=DirectRenderer.numosSky;
        if(numos){
            // Vanilla's far plane is the view distance, and what lies past it is the sky's: the
            // ground under the NUMOS sky has to reach its horizon.
            float[] p=DirectTransforms.projection();float near=p[14]/(p[10]-1),far=16384;
            if(near>0&&near<far){p[10]=-(far+near)/(far-near);p[14]=-2*far*near/(far-near);}
        }
        DirectGameWorld.environment(game.g,partial);
        DirectRenderer.medium(camera.a(ln.g)); // Eye in water (ln.g); vanilla's underwater fog test.
        atmosphere(renderer,game,camera,partial);
        DirectRenderer.terrainView(DirectGameWorld.originX,DirectGameWorld.originY,DirectGameWorld.originZ);
        sr frustum=new sr();frustum.a(DirectGameWorld.originX,DirectGameWorld.originY,DirectGameWorld.originZ);
        DirectGameWorld.sky(game.g,partial);
        if(numos)DirectGameWorld.ground(game.g);
        DirectGameWorld.terrain(game.g,camera,0,partial);
        DirectGameWorld.pump(game.g,camera,false);
        DirectGameWorld.entities(game.g,camera.e(partial),frustum,partial);
        DirectRenderer.sprite=1;try{game.j.b(camera,partial);game.j.a(camera,partial);}finally{DirectRenderer.sprite=0;}
        if(camera instanceof gs&&game.y!=null&&!game.z.z){
            gs player=(gs)camera;game.g.a(player,game.y,0,player.c.b(),partial);if(!DirectGameOverlays.outline(game))game.g.b(player,game.y,0,player.c.b(),partial);
        }
        DirectGameOverlays.lightLevels(game);
        DirectGameOverlays.heldLights(game,partial);
        // Weather geometry, including rain/snow and splash particles.
        if(mcrtx.bridge.McrtxSettings.GAME_RAIN.on()){DirectRenderer.sprite=2;try{renderer.c(partial);}finally{DirectRenderer.sprite=0;}}
        // Clouds use the same CPU tessellator as other transient effects. The NUMOS sky has its own.
        if(!numos)game.g.b(partial);
        DirectRenderer.layer=2;DirectRenderer.ui=false;DirectRenderer.alphaEnabled=true;
        DirectRenderer.blendEnabled=false;DirectRenderer.cullEnabled=true;DirectRenderer.color=0xffffffff;
        DirectTransforms.select(5889);DirectTransforms.loadIdentity();
        DirectTransforms.perspective(mcrtx.bridge.McrtxSettings.VIEW_MODEL_FOV.get(),(float)game.d/game.e,.05f,128);
        DirectTransforms.select(5888);
        // The first-person body has its own arms: of vanilla's hand pass only the fire, water and
        // in-block overlays remain.
        if(!mcrtx.bridge.McrtxSettings.FIRST_PERSON_BODY.on())renderer.b(partial,0);
        else if(!game.z.A&&!game.i.N()){DirectTransforms.loadIdentity();renderer.c.b(partial);}
        DirectRenderer.layer=0;
    }
}
