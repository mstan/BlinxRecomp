#include "title_mod.h"
#include "visual_mod_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define BLINX_SHA "e6b7cd8a5527dd001e05bb3e881d9b24ffc58824ff67def394215ddbc8009249"
static const struct PilotTitleModHost *host;
static unsigned numerator,denominator,adaptive,phase,phase_dirty=1,projection_seen,frame_aspect[2];
static unsigned frame_mode;
static unsigned cover_active;
enum { TUTORIAL_RING = 12 };
static int wide_tutorial;
static FILE *trace;
static unsigned trace_count;
static unsigned trace_ui_only,trace_ready;
static const char *trace_trigger;
static unsigned trace_armed;
static void fail(const char *reason)
{fprintf(stderr,"[TITLE MOD STOP] %s\n",reason);fflush(stderr);exit(2);}
static void read_data(unsigned address,void *data,unsigned bytes)
{if(!host->read(address,data,bytes))fail("Blinx mod data is unavailable");}
static unsigned mode(void)
{
    if(phase_dirty) {
        float progress,dim;unsigned held;
        read_data(0x50a57c,&phase,4);phase&=0x7f;
        /* A4CA0 draws the original mechanical covers whenever their animation
         * is running or held closed. Its independent glow also covers menus.
         * Read current controls, never the pending destination screen. */
        read_data(0x62f308,&progress,4);read_data(0x62ff34,&held,4);
        read_data(0x50aa64,&dim,4);
        cover_active=(isfinite(progress) && progress!=0) || held || (isfinite(dim) && dim!=0);
        phase_dirty=0;
    }
    return phase;
}
static int bound_resource(unsigned record)
{
    unsigned slot,bound,texture=0;
    read_data(record+28,&slot,4);read_data(0x142e58,&bound,4);
    if(slot<1024)read_data(0x8d2860+slot*4,&texture,4);
    return texture && texture==bound;
}
/* Screen 10 replays the stage behind the Results overlay. */
static int scene_mode(void){unsigned value=mode();return value==9 || value==10;}
static void open_trace(void)
{
    const char *path=getenv("BLINX_MOD_DRAW_TRACE");
    if(path && *path){trace=fopen(path,"wb");if(!trace)fail("mod draw trace cannot be opened");}
    const char *filter=getenv("BLINX_MOD_DRAW_TRACE_UI_ONLY");
    trace_ui_only=filter && !strcmp(filter,"menu") ? 6 : filter && !strcmp(filter,"fans") ? 5 : filter && !strcmp(filter,"raster") ? 4 :
        filter && !strcmp(filter,"effects") ? 3 :
        filter && !strcmp(filter,"populated") ? 2 : filter && !strcmp(filter,"1");
    trace_trigger=getenv("BLINX_MOD_DRAW_TRACE_TRIGGER");
    trace_armed=!trace_trigger || !*trace_trigger;
}
static void aspect(unsigned *n,unsigned *d)
{
    *n=numerator;*d=denominator;
    if(adaptive) {
        unsigned size[2];
        if(host->client_size(size)) {
            if((unsigned long long)size[0]*3<(unsigned long long)size[1]*4){*n=4;*d=3;}
            else if((unsigned long long)size[0]*9>(unsigned long long)size[1]*32){*n=32;*d=9;}
            else {*n=size[0];*d=size[1];}
        }
    }
}
static void transform(unsigned state,unsigned address,unsigned caller)
{
    if(state!=1 || address!=0x39d910 || caller!=0x2c898)return;
    phase_dirty=1;
    if(!scene_mode() && !cover_active)return;
    float matrix[16];read_data(address,matrix,sizeof(matrix));
    /* This is the original perspective builder's negative 4:3 aspect. Change
     * its data before SetTransform and the title's following matrix copy;
     * CPU screen-space/culling consumers consequently see the same frustum. */
    if(!isfinite(matrix[0]) || !isfinite(matrix[5]) || matrix[0]==0 ||
       fabsf(-matrix[5]/matrix[0]-4.0f/3.0f)>.001f)fail("unexpected original Blinx projection");
    unsigned n,d;aspect(&n,&d);
    float value=matrix[0]*(4.0f*d/(3.0f*n));
    if(!host->write_data(address,&value,4))fail("Blinx projection data is not writable");
    projection_seen=1;
    frame_aspect[0]=n;frame_aspect[1]=d;
}
static void draw(struct PilotTitleModDraw *draw)
{
    int scene=scene_mode();
    if((!(scene && projection_seen) && !cover_active) || !draw->positions || draw->count>4096 || draw->stride<8 ||
       (draw->position_type!=0x22 && draw->position_type!=0x32 && draw->position_type!=0x42 && draw->position_type!=0x72))return;
    int marker=0;
    /* 36180's projected billboard quads are consumed by the ordinary queued
     * draw at 33172, including the damaged-enemy gauge. Their centers already
     * follow the wider projection; their pixel radii still use its vertical
     * focal length. Other meshes in that queue have a different contract. */
    int queued_marker=draw->caller==0x33172 && draw->primitive==6 && draw->count==4 &&
        draw->position_type==0x32 && draw->stride>=12 && draw->depth_test && !draw->depth_write;
    if(queued_marker) {
        float z;memcpy(&z,draw->positions+8,4);
        if(!isfinite(z))queued_marker=0;
        for(unsigned i=1;i<4 && queued_marker;++i) {
            float other;memcpy(&other,draw->positions+i*draw->stride+8,4);
            if(!isfinite(other) || other!=z)queued_marker=0;
        }
    }
    if((draw->caller==0x33811 || queued_marker) && draw->depth_test) {
        unsigned programs[2];read_data(0x6678a8,programs,sizeof(programs));
        marker=(programs[0] && draw->shader==programs[0]) || (programs[1] && draw->shader==programs[1]);
    }
    int sprite=draw->caller==0x30c0a || marker || (draw->caller==0x33811 && !draw->depth_test);
    int camera_sprite=draw->caller==0x30c0a && draw->depth_test;
    int text=draw->caller==0xef2ae || draw->caller==0xef8a4 || draw->caller==0xf183a;
    /* The ordinary gameplay scene is rendered into a texture and copied to
     * the backbuffer by 9D9DB. Its camera proxies and world markers need the
     * same placement there. Keep offscreen UI/effect producers unchanged. */
    int excluded_target=!draw->default_target && !camera_sprite && !marker;
    int tracing=trace && trace_armed && trace_count<(trace_ui_only==6?2048u:1024u);
    if(excluded_target && !tracing)return;
    if(!sprite && !text && !tracing)return;
    float min_x=1e20f,min_y=1e20f,max_x=-1e20f,max_y=-1e20f;
    for(unsigned i=0;i<draw->count;++i) {
        float xy[2];memcpy(xy,draw->positions+i*draw->stride,8);
        if(!isfinite(xy[0]) || !isfinite(xy[1]))return;
        if(xy[0]<min_x)min_x=xy[0];
        if(xy[0]>max_x)max_x=xy[0];
        if(xy[1]<min_y)min_y=xy[1];
        if(xy[1]>max_y)max_y=xy[1];
    }
    if(tracing && (trace_ui_only!=2 || trace_ready) &&
       (trace_ui_only!=6 || (!draw->depth_test && draw->count<=24)) &&
       (trace_ui_only!=5 || (draw->primitive==6 && draw->count>=4 &&
                            (draw->caller==0x33172 || draw->caller==0x33811))) &&
       (trace_ui_only!=4 || (draw->caller==0x30c0a && draw->default_target && draw->count==4 &&
                            fabsf(min_x+320)<.001f && fabsf(max_x-320)<.001f &&
                            fabsf(min_y+240)<.001f && fabsf(max_y-240)<.001f)) &&
       (trace_ui_only!=3 || (!draw->depth_test && draw->count<=24 &&
                            max_x-min_x>=500 && max_y-min_y<=64)) &&
       (!trace_ui_only || trace_ui_only==5 || trace_ui_only==6 || sprite || text || draw->caller==0x33811 || !draw->depth_test)) {
        float z=0,first[2];memcpy(first,draw->positions,8);if(draw->position_type!=0x22)memcpy(&z,draw->positions+8,4);
        unsigned textures[4],frame,time_state;read_data(0x142e58,textures,sizeof(textures));read_data(0x50a464,&frame,4);read_data(0x50a428,&time_state,4);
        fprintf(trace,"%u %08x %08x %u %u %.6g %.6g %.6g %.6g z=%.9g depth=%u/%u target=%u frame=%u time=%u textures=%08x,%08x,%08x,%08x first=%.9g,%.9g mode=%u\n",trace_count++,draw->caller,
            draw->shader,draw->position_type,draw->count,min_x,min_y,max_x,max_y,z,draw->depth_test,draw->depth_write,
            draw->default_target,frame,time_state,textures[0],textures[1],textures[2],textures[3],first[0],first[1],mode());fflush(trace);
    }
    if(excluded_target)return;
    /* 30B16 submits ordinary screen-space sprites through the title's 2D
     * shader. World geometry and full-screen history/effect passes retain
     * their projection and raster mapping. Other UI helpers are added only
     * after identifying their actual position contract. */
    if(!sprite && !text)return;
    /* The ordinary sprite queue stores centered XY; its original shader adds
     * c121=(320,240,0,0). Font FVF submits absolute screen pixels instead. */
    if(sprite){min_x+=320;max_x+=320;min_y+=240;max_y+=240;}
    /* 14F90 slides and zooms both ssl_rXX round-preview images during a
     * selection change. Their partial quads remain full-raster artwork;
     * geometric full-screen tests stop recognizing them mid-animation.
     * Match the live catalogue owners, including the outgoing preview. */
    if(mode()==5 && draw->caller==0x33811 && draw->default_target &&
       !draw->depth_test && draw->count==4 && draw->position_type==0x32 &&
       max_x-min_x>=600 && max_y-min_y>=400) {
        for(unsigned i=0;i<9;++i)if(bound_resource(0x1e3500+32*i))return;
    }
    /* The cover atlas is three resources: mechanical panels, their glow,
     * and the separate Now Loading label. Stretch only panels/glow together,
     * including partial opening/closing quads and menu-side transition frames.
     * Resolve live owner handles so stage reloads cannot stale this identity. */
    if(cover_active && draw->caller==0x33811 && draw->default_target &&
       !draw->depth_test && draw->count==4 && draw->position_type==0x32 &&
       (bound_resource(0x23b168) || bound_resource(0x23b188))) {
        /* Stage Select holds the same cover atlas around its proportional
         * controls. Its lower-right panel (A55A5: X=183..640, height=220)
         * otherwise stretches its corner over the Stage 1 node. Move that
         * corner toward the centered menu while retaining the full right edge.
         * Its original closing progress blends the adjustment away as
         * the shutter closes, preserving the original closed seams. */
        if(mode()==5 && fabsf(min_x-183)<.01f && fabsf(max_x-640)<.01f &&
           fabsf(max_y-min_y-220)<.01f && bound_resource(0x23b168)) {
            unsigned n,d;aspect(&n,&d);
            float progress;read_data(0x62f308,&progress,4);
            float reveal=isfinite(progress)?1-progress:0;
            if(reveal<0)reveal=0;
            if(reveal>1)reveal=1;
            float scale=1-(109.6f/457)*(1-4.0f*d/(3.0f*n))*reveal;
            if(scale<1){draw->x_scale=scale;draw->x_anchor=640;}
        }
        return;
    }
    if(!camera_sprite && min_x<=1 && max_x>=639 && min_y<=1 && max_y>=479)return;
    /* The full-screen tint/fade uses 30C0A with depth testing enabled, both
     * during Retry and its surrounding lifecycle. That helper also submits
     * world visibility proxies; preserve only this exact raster-covering
     * quad, including its constant near-raster depth, without a time-state
     * condition that would leave a narrow prior tint in frame history. */
    if(camera_sprite && draw->default_target && draw->count==4 &&
       draw->position_type==0x32 && draw->stride>=12 && !draw->depth_write &&
       fabsf(min_x)<.001f && fabsf(max_x-640)<.001f &&
       fabsf(min_y)<.001f && fabsf(max_y-480)<.001f) {
        int raster_quad=1;
        for(unsigned i=0;i<4;++i) {
            float z;memcpy(&z,draw->positions+i*draw->stride+8,4);
            if(!isfinite(z) || fabsf(z-1)>.001f)raster_quad=0;
        }
        if(raster_quad)return;
    }
    /* Automatic Retry draws six full-width 12-pixel tape-noise strips through
     * the ordinary sprite queue. They cover the scene, so retaining their
     * original raster mapping fills the wide frame. Resolve o_noise through
     * the title's live catalogue/owner table; resource handles change on load.
     * Do not exempt similarly sized HUD/dialog sprites or offscreen effects. */
    if(draw->caller==0x33811 && !draw->depth_test && draw->count==4 &&
       draw->position_type==0x32 && min_x>=-1 && min_x<=1 &&
       max_x>=639 && max_x<=641 && max_y-min_y>0 && max_y-min_y<=64) {
        unsigned slot,bound,noise=0;
        read_data(0x1e220c,&slot,4);read_data(0x142e58,&bound,4);
        if(slot<1024)read_data(0x8d2860+slot*4,&noise,4);
        if(noise && bound==noise)return;
    }
    unsigned n=frame_aspect[0],d=frame_aspect[1];
    if(cover_active)aspect(&n,&d);
    draw->x_scale=4.0f*d/(3.0f*n);draw->x_anchor=320;
    /* EA060 draws the cropped controller and HOLD/TAP label across the
     * lower HUD boundary. Its button pulse is already in the left strip.
     * The crystal ring is placed separately at creation below. */
    if(mode()==9 && draw->default_target) {
        if(draw->caller==0x33811 && !draw->depth_test && draw->count==4 &&
           min_x>=41 && max_x<=171 && min_y>=273 && max_y<=403 &&
           (bound_resource(0x23b880) || bound_resource(0x23b940) || bound_resource(0x23b960) ||
            bound_resource(0x23b9a8) || bound_resource(0x23ba68) || bound_resource(0x23ba88))) {
            draw->x_anchor=0;return;
        }
    }
    /* 1E1D0 draws the Round word and digit separately from h_select_round.
     * Keep both proportional, sharing the label slot's left edge as it
     * follows the stretched upper-right mechanical panel. The same atlas's
     * Stage Select heading elsewhere retains its existing placement. */
    if(mode()==5 && draw->caller==0x33811 && !draw->depth_test &&
       draw->default_target && draw->count==4 && draw->position_type==0x32 &&
       min_x>=478 && max_x<=608 && min_y>=38 && max_y<=72 &&
       (bound_resource(0x23b278) || bound_resource(0x23b320))) {
        draw->x_anchor=479;return;
    }
    /* The original four/nine-slot inventory frame has a long decorative
     * continuation down to the bottom raster (captured 33811 queue, 64x128 +
     * 64x20 pieces). In the wide HUD it leaves a detached hanging spike.
     * Keep the actual trash icons/count and place only this frame beyond the
     * right clip edge. At native 4:3 retain the original artwork. */
    if(mode()==9 && draw->caller==0x33811 && !draw->depth_test &&
       draw->default_target && draw->count==4 && draw->position_type==0x32 &&
       min_x>=448 && max_x<=640 && min_y>=160 && max_y<=480 &&
       draw->x_scale<1 && (bound_resource(0x1e2290) || bound_resource(0x1e22b0))) {
        draw->x_anchor=(641-min_x*draw->x_scale)/(1-draw->x_scale);
        return;
    }
    /* The billboard quad's center already follows the wide projection.
     * Correct its original-pixel width around that center, including the
     * original health gauge. Depth alone cannot identify this contract. */
    if(marker){draw->x_anchor=(min_x+max_x)*.5f;return;}
    /* A18C0 stacks up to ten currency pickup notices above the Gold total.
     * The third notice crosses Y=320, so classifying each row by the bottom
     * HUD band split one stack between two anchors. Keep its banner, panel
     * and number glyphs together throughout the complete original stack. */
    if(mode()==9 && draw->caller==0x33811 && !draw->depth_test &&
       draw->default_target && draw->count==4 && draw->position_type==0x32 &&
       min_x>=49 && max_x<=194 && min_y>=190 && max_y<=382 &&
       (bound_resource(0x23b578) || bound_resource(0x23b5a0) || bound_resource(0x23b5e0))) {
        draw->x_anchor=0;return;
    }
    /* The same immediate sprite helper draws the depth-tested visibility
     * proxies. Those follow the camera, including beyond the old 4:3 edges;
     * a proxy is never an edge-anchored HUD item or a full-screen effect. */
    if(mode()==9 && !camera_sprite && min_y>=-32 && max_y<=160) {
        if(max_x<=270)draw->x_anchor=0;
        else if(min_x>=400)draw->x_anchor=640;
    }
    /* The lower strip has three independent groups: crystal queue through
     * X=216, centered time controls, and trash inventory from X=448 onward.
     * Apply these bounds to absolute screen pixels, including sprite bias. */
    if(mode()==9 && !camera_sprite && min_y>=320 && max_y<=480) {
        /* The slot-frame artwork occupies a padded 0..256 quad. Its visible
         * circles belong to the crystal queue; the adjacent rewind button
         * starts at X=218 and must retain the centered time-control anchor. */
        if(max_x<=216 || (min_x<=1 && max_x<=256))draw->x_anchor=0;
        else if(min_x>=448)draw->x_anchor=640;
    }
}
static void present(void)
{
    phase_dirty=1;
    if(trace && !trace_armed) {
        FILE *trigger=fopen(trace_trigger,"rb");
        if(trigger){fclose(trigger);trace_armed=1;}
    }
    if(frame_mode) {
        unsigned paused=0,stage=0;read_data(0x50a534,&paused,4);read_data(0x50312c,&stage,4);
        /* Movies, menus, pause and stage changes have independent history.
         * Synthetic frames never run this callback or any guest operation. */
        host->frame_scope(mode()==9 && !paused?stage+1:0);
    }
    if(trace && trace_ui_only==2 && !trace_ready && mode()==9) {
        unsigned player;unsigned char counts[2];read_data(0x4eb6c4,&player,4);
        if(player && player<0x4000000-0x177) {
            read_data(player+0x175,counts,2);trace_ready=counts[0] || counts[1];
        }
    }
    unsigned n=4,d=3;
    if(scene_mode() && projection_seen){n=frame_aspect[0];d=frame_aspect[1];}
    if(cover_active)aspect(&n,&d);
    if(!host->frame_shape(n,d))fail("unsupported mod presentation shape");
    phase_dirty=1;
}
static const struct PilotTitleMod *visual_open(const struct PilotTitleModHost *api)
{
    const char *path=getenv("XLLE_PILOT_MOD_PLAN");
    /* Shared release hosts use the common plan input. Retain the older game
     * tool input for existing development commands; it cannot override it. */
    if(!path || !*path)path=getenv("BLINX_MOD_PLAN");
    if(!path || !*path)return NULL;
    if(!api || api->abi!=PILOT_TITLE_MOD_ABI || strcmp(api->xbe_sha256,BLINX_SHA))fail("widescreen title identity mismatch");
    host=api;
    FILE *file=fopen(path,"rb");if(!file)fail("resolved mod plan is unavailable");
    char header[64];if(!fgets(header,sizeof(header),file))fail("empty resolved mod plan");rewind(file);
    if(!strncmp(header,"xlle-mod-plan 2",15)) {
        struct PilotVisualPlan plan;
        if(!pilot_visual_plan_read(file,&plan)){fclose(file);fail("invalid resolved visual mod plan");}
        fclose(file);
        if(strcmp(plan.identity,BLINX_SHA) ||
           ((plan.operations&PILOT_MOD_ASPECT) && strcmp(plan.aspect_plugin,"blinx.widescreen")))
            fail("visual mod title/plugin identity mismatch");
        unsigned wide=plan.operations&PILOT_MOD_ASPECT;
        if(wide) {
            unsigned literal;read_data(0x2c86b,&literal,4);
            if(literal!=0xbfaaaaab)fail("Blinx projection call-site guard differs");
        }
        if(plan.options.frame_mode && !host->frame_scope)fail("frame-rate scope callback is unavailable");
        if(!plan.operations)return NULL;
        if(!host->visual_mods || !host->visual_mods(&plan.options))fail("visual mod options are unsupported by this build/profile");
        numerator=plan.options.aspect_numerator;denominator=plan.options.aspect_denominator;adaptive=plan.adaptive;
        frame_mode=plan.options.frame_mode;
        if(wide && !host->presentation(numerator,denominator,720))fail("unsupported visual mod presentation");
        fprintf(stderr,"[MOD] visual-plan=2 operations=%u aspect=%u:%u adaptive=%u height=%u ssaa=%u aa=%u aniso=%u frames=%u/%u\n",
            plan.operations,numerator,denominator,adaptive,plan.options.internal_height,plan.options.supersample,
            plan.options.antialiasing,plan.options.anisotropy,plan.options.frame_mode,plan.options.frame_rate);
        static struct PilotTitleMod combined;
        combined=(struct PilotTitleMod){PILOT_TITLE_MOD_ABI,wide?transform:NULL,wide?draw:NULL,(wide||frame_mode)?present:NULL};
        if(wide)open_trace();
        return &combined;
    }
    char package[96],version[32],plugin[96],identity[65],extra;
    int fields=fscanf(file,"xlle-mod-plan 1\npackage %95s %31s\nplugin %95s\nidentity %64s\naspect %u %u\nadaptive %u\n %c",
        package,version,plugin,identity,&numerator,&denominator,&adaptive,&extra);
    fclose(file);
    if(fields!=7 || strcmp(package,"blinx.enhancement.widescreen") || strcmp(version,"1.0.0") ||
       strcmp(plugin,"blinx.widescreen") || strcmp(identity,BLINX_SHA) || adaptive>1)
        fail("invalid resolved widescreen mod plan");
    unsigned literal;read_data(0x2c86b,&literal,4);
    if(literal!=0xbfaaaaab)fail("Blinx projection call-site guard differs");
    if(!host->presentation(numerator,denominator,720))fail("aspect is outside 4:3 through 32:9 or backend is unsupported");
    open_trace();
    fprintf(stderr,"[MOD] package=%s version=%s plugin=%s aspect=%u:%u adaptive=%u original-image=unchanged\n",
        package,version,plugin,numerator,denominator,adaptive);
    static const struct PilotTitleMod result={PILOT_TITLE_MOD_ABI,transform,draw,present};return &result;
}
#include "blur_removal.inc"
#include "cheats.inc"
#include "visibility.inc"
static int title_function(struct PilotTitleModCall *call)
{
    if(call->id==TUTORIAL_RING) {
        /* Only EA926 supplies the crystal queue marker. EA2F0 copies its
         * caller's temporary position into the animated effect. Shift the
         * center once by half the extra width, then restore that local. */
        if(!wide_tutorial || call->caller!=0xea92b)return 0;
        unsigned position=call->arguments[0];
        if(!call->phase) {
            float center[2];read_data(position,center,sizeof(center));
            if(center[0]!=-250 || center[1]!=180 || call->arguments[2]!=1)return 0;
            unsigned n,d;aspect(&n,&d);
            if(n*3<=d*4)return 0;
            float left=center[0]-(240.f*n/d-320.f);
            if(!host->write_data(position,&left,4))fail("crystal cue position unavailable");
            call->scratch=1;
        } else if(call->scratch) {
            const float x=-250;
            if(!host->write_data(position,&x,4))fail("crystal cue restore failed");
        }
        return 0;
    }
    if(call->id==VISIBILITY_SPHERE)return visibility_function(call);
    return (no_time_limit || more_stock || infinite_controls)?cheat_function(call):0;
}
const struct PilotTitleMod *pilot_title_mod_open(const struct PilotTitleModHost *api)
{
    blur_removal_configure(api);
    const struct PilotTitleMod *visual=visual_open(api);
    cheats_configure();
    int visibility=visual && visual->transform;
    wide_tutorial=visibility;
    if(!visibility && !no_time_limit && !more_stock && !infinite_controls)return visual;
    if(!api || api->abi!=PILOT_TITLE_MOD_ABI || strcmp(api->xbe_sha256,BLINX_SHA) || !api->invoke)
        fail("cheat title identity mismatch");
    host=api;
    static struct PilotTitleMod combined;
    combined=visual?*visual:(struct PilotTitleMod){PILOT_TITLE_MOD_ABI};
    combined.function=title_function;
    return &combined;
}
