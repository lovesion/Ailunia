// Offline measurement only. A real CPU renderer of the same Ailunia command stream.
// Compile in a separate directory instead of the Vulkan shim. Never install this probe.
#include "ailunia_zui.h"
#include <wayland-client.h>
#include <cairo.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>
#include <string>
#include <string_view>
#include <limits>
#include <utility>
#include "soft5-shapes.h"
#include "soft5-images.h"

namespace soft_probe {
using Image=std::unique_ptr<cairo_surface_t,decltype(&cairo_surface_destroy)>;
using Paint=std::unique_ptr<cairo_t,decltype(&cairo_destroy)>;
static bool valid(std::uint32_t w,std::uint32_t h) {
  return w>0 && h>0 && w<=16384 && h<=16384 && std::uint64_t(w)*h<=(1ULL<<26);
}
static Image blank(int width,int height,bool color=true){
  return {cairo_image_surface_create(color?CAIRO_FORMAT_ARGB32:CAIRO_FORMAT_A8,width,height),cairo_surface_destroy};
}
static bool good(const Image& p){return p && !cairo_surface_status(p.get());}
static std::uint64_t bytes(const Image& p){return p?std::uint64_t(cairo_image_surface_get_height(p.get()))*cairo_image_surface_get_stride(p.get()):0;}
static bool write(Image& bitmap,unsigned x,unsigned y,unsigned w,unsigned h,const std::uint8_t* src,unsigned stride) {
  if(!good(bitmap)||!src||!valid(w,h))return false;
  const auto bw=unsigned(cairo_image_surface_get_width(bitmap.get()));
  const auto bh=unsigned(cairo_image_surface_get_height(bitmap.get()));
  const bool color=cairo_image_surface_get_format(bitmap.get())==CAIRO_FORMAT_ARGB32;
  if (w>bw || h>bh || x>bw-w || y>bh-h || stride<w*(color?4:1))return false;
  cairo_surface_flush(bitmap.get());
  auto* d=cairo_image_surface_get_data(bitmap.get());
  const auto pitch=cairo_image_surface_get_stride(bitmap.get());
  for(unsigned j=0;j<h;j++){
    const auto* in=src+std::size_t(j)*stride;
    auto* dst=d+std::size_t(j+y)*pitch+x*(color?4:1);
    if(!color) {std::memcpy(dst,in,w); continue;}
    for(unsigned i=0;i<w;i++) {
      dst[4*i]=in[4*i+2]; dst[4*i+1]=in[4*i+1]; dst[4*i+2]=in[4*i]; dst[4*i+3]=in[4*i+3];
    }
  }
  cairo_surface_mark_dirty_rectangle(bitmap.get(),x,y,w,h);
  return good(bitmap);
}
struct Atlas {
  wl_shm* shm=nullptr;
  std::uint64_t generation=0;
  std::unordered_map<std::string,Image> images;
  std::vector<Image> pages;
  ~Atlas() {if(shm)wl_shm_destroy(shm);}
};
static std::unordered_map<wl_display*,std::weak_ptr<Atlas>> shared;
static std::uint64_t next=1;
static void global(void* data, wl_registry* reg, std::uint32_t name,const char* iface,std::uint32_t) {
  auto& atlas=*static_cast<Atlas*>(data);
  if(!atlas.shm && !std::strcmp(iface,wl_shm_interface.name)) {
    atlas.shm=static_cast<wl_shm*>(wl_registry_bind(reg,name,&wl_shm_interface,1));
    static const wl_shm_listener caps{[](void*,wl_shm*,std::uint32_t){}};
    if(atlas.shm)wl_shm_add_listener(atlas.shm,&caps,nullptr);
  }
}
static std::shared_ptr<Atlas> getAtlas(wl_display* display){
  if(auto a=shared[display].lock())return a;
  auto a=std::make_shared<Atlas>();a->generation=next++;
  wl_event_queue* queue=wl_display_create_queue(display);
  if(!queue)return {};
  auto* wrap=static_cast<wl_display*>(wl_proxy_create_wrapper(display));
  if(!wrap){ wl_event_queue_destroy(queue);return {}; }
  wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrap),queue);
  auto* reg=wl_display_get_registry(wrap);
  wl_proxy_wrapper_destroy(wrap);
  static const wl_registry_listener listener{global,[](void*,wl_registry*,std::uint32_t){}};
  bool ok=reg && wl_registry_add_listener(reg,&listener,a.get())==0 && wl_display_roundtrip_queue(display,queue)>=0 && a->shm;
  if(reg)wl_registry_destroy(reg);
  if(a->shm)wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(a->shm),nullptr);
  wl_event_queue_destroy(queue);
  if(!ok)return {};
  shared[display]=a;
  return a;
}
struct Buffer {
  wl_buffer* proxy{};
  void* data=MAP_FAILED;
  size_t length=0;
  Image image{nullptr,cairo_surface_destroy};
  bool busy=false;
  unsigned w=0,h=0;
  ~Buffer(){
    image.reset();
    if(proxy)wl_buffer_destroy(proxy);
    if(data!=MAP_FAILED)munmap(data,length);
  }
  static void release(void* b,wl_buffer*){static_cast<Buffer*>(b)->busy=false;}
  bool init(wl_shm* shm, unsigned width,unsigned height){
    if(!valid(width,height))return false;
    w=width;h=height;length=std::size_t(w)*h*4;
    const int fd=memfd_create("ailunia-qa-shm",MFD_CLOEXEC);
    if(fd<0)return false;
    if(ftruncate(fd,length)==0)data=mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    wl_shm_pool* pool=data!=MAP_FAILED?wl_shm_create_pool(shm,fd,int(length)):nullptr;
    close(fd);
    if(!pool)return false;
    proxy=wl_shm_pool_create_buffer(pool,0,w,h,w*4,WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    static const wl_buffer_listener freed{release};
    if(!proxy||wl_buffer_add_listener(proxy,&freed,this)!=0)return false;
    image.reset(cairo_image_surface_create_for_data(static_cast<unsigned char*>(data),CAIRO_FORMAT_ARGB32,w,h,w*4));
    return good(image);
  }
};
}
struct ailunia_zui {
  wl_surface* surface{};
  ailunia_zui_size size{};
  bool passive=false;
  std::shared_ptr<soft_probe::Atlas> atlas;
  std::vector<std::unique_ptr<soft_probe::Buffer>> buffers;
  std::uint64_t last=0,draws=0,cpu=0,writes=0,peak=0;
  soft_probe::Buffer* back() {
    for(auto& p:buffers)if(!p->busy&&p->w==size.width&&p->h==size.height)return p.get();
    std::erase_if(buffers,[](const auto& p){return !p->busy;});
    if(buffers.size()>=4)return nullptr;
    auto p=std::make_unique<soft_probe::Buffer>();
    if(!p->init(atlas->shm,size.width,size.height))return nullptr;
    buffers.push_back(std::move(p));
    size_t resident=0;for(auto& x:buffers)resident+=x->length;
    peak=std::max(peak,std::uint64_t(resident));
    return buffers.back().get();
  }
};
static std::vector<ailunia_zui*> handles;
extern "C" {
const char* ailunia_zui_version(){return "0.3.0-local-cpu-probe";}
const char* ailunia_zui_zui_version(){return "CPU-PROBE";}
std::uint32_t ailunia_zui_abi_version(){return AILUNIA_ZUI_ABI_VERSION;}
std::uint64_t ailunia_zui_now_ns(){
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
ailunia_zui* ailunia_zui_create(const ailunia_zui_surface* s,ailunia_zui_size size,int32_t* err){
  if(err)*err=1;
  if(!s||!s->surface||!s->display||!soft_probe::valid(size.width,size.height)||!(size.scale>0))return nullptr;
  auto a=soft_probe::getAtlas(static_cast<wl_display*>(s->display));
  if(!a)return nullptr;
  auto c=std::make_unique<ailunia_zui>();
  c->atlas=std::move(a);c->surface=static_cast<wl_surface*>(s->surface);c->size=size;
  handles.push_back(c.get());
  if(err)*err=AILUNIA_ZUI_OK;
  std::fprintf(stderr,"QA_SOFT created width=%u height=%u scale=%.3f\n",size.width,size.height,size.scale);
  return c.release();
}
void ailunia_zui_destroy(ailunia_zui* c){
  if(!c)return;
  std::fprintf(stderr,"QA_SOFT done width=%u height=%u frames=%lu ns=%lu pixels=%lu high=%lu\n",c->size.width,c->size.height,c->draws,c->cpu,c->writes,c->peak);
  std::erase(handles,c);
  delete c;
  std::erase_if(soft_probe::shared,[](const auto& it){return it.second.expired();});
}
uint64_t ailunia_zui_atlas_generation(const ailunia_zui* c){return c?c->atlas->generation:0;}
int32_t ailunia_zui_uses_lavapipe(const ailunia_zui*){return 0;}
int32_t ailunia_zui_resize(ailunia_zui* c,ailunia_zui_size size){
  if(!c||!soft_probe::valid(size.width,size.height)||!(size.scale>0))return 3;
  c->size=size;return 0;
}
int32_t ailunia_zui_picture(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  if(!c||!key||!*key||!soft_probe::valid(w,h))return 3;
  auto img=soft_probe::blank(w,h);
  if(!soft_probe::write(img,0,0,w,h,data,w*4))return 2;
  c->atlas->images.insert_or_assign(key,std::move(img));return 0;
}
int32_t ailunia_zui_picture_exact(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  return ailunia_zui_picture(c,key,w,h,data);
}
int32_t ailunia_zui_picture_repeat(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  return ailunia_zui_picture(c,key,w,h,data);
}
void ailunia_zui_picture_drop(ailunia_zui* c,const char* key){
  if(c&&key)c->atlas->images.erase(key);
}
int32_t ailunia_zui_picture_present(ailunia_zui* c,const char* key){
  return (c&&key&&c->atlas->images.contains(key))?1:0;
}
void ailunia_zui_picture_trim(ailunia_zui* c,uint64_t budget){
  if(!c)return;
  size_t total=0;
  for(const auto& [key,img]:c->atlas->images)total+=soft_probe::bytes(img);
  if(total>budget)c->atlas->images.clear();
}
void ailunia_zui_set_idle_release(ailunia_zui* c,int allow){if(c)c->passive=allow!=0;}
void ailunia_zui_trim_idle(){
  const auto t=ailunia_zui_now_ns();
  for(auto* c:handles) {
    if(c->last>0 && t-c->last>2000000000ULL) {
      // Keep every in-use mapping visible in RSS. Only drop released buffers.
      std::erase_if(c->buffers,[](const auto& p){return !p->busy;});
    }
  }
}
void ailunia_zui_memory_info(ailunia_zui* c,ailunia_zui_memory* out){
  if(!out)return;
  *out={};if(!c)return;
  for(const auto& p:c->buffers)out->swapchain+=p->length;
  for(const auto& p:c->atlas->pages)out->glyphs+=soft_probe::bytes(p);
  for(const auto& [key,img]:c->atlas->images)out->pictures+=soft_probe::bytes(img);
  out->images=c->atlas->images.size();
}
int32_t ailunia_zui_glyph_page(ailunia_zui* c,int colored,uint32_t* out){
  if(!c||!out)return 3;
  auto p=soft_probe::blank(1024,1024,colored!=0);
  if(!soft_probe::good(p))return 2;
  c->atlas->pages.push_back(std::move(p));*out=c->atlas->pages.size();return 0;
}
void ailunia_zui_glyph_update(ailunia_zui* c,uint32_t id,uint32_t x,uint32_t y,uint32_t w,uint32_t h,const uint8_t* src,uint32_t row){
  if(!c||!id||id>c->atlas->pages.size()||!soft_probe::write(c->atlas->pages[id-1],x,y,w,h,src,row)){
    std::fprintf(stderr,"QA_SOFT failed glyph %u %ux%u row %u\n",id,w,h,row);
  }
}
int32_t ailunia_zui_submit(ailunia_zui* c,uint64_t,const ailunia_zui_command* cmds,size_t n,
                          const ailunia_zui_quad* quads,size_t total,ailunia_zui_color bg,ailunia_zui_frame* frame) {
  if(!c||(!cmds&&n)||(!quads&&total)||!frame)return 3;
  *frame={};
  const auto start=ailunia_zui_now_ns();
  auto* buffer=c->back();
  if(!buffer){std::fprintf(stderr,"QA_SOFT failed buffer\n");return 2;}
  soft_probe::Paint cr(cairo_create(buffer->image.get()),cairo_destroy);
  auto* ctx=cr.get();
  cairo_set_operator(ctx,CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba(ctx,bg.r,bg.g,bg.b,bg.a);
  cairo_paint(ctx);
  cairo_set_operator(ctx,CAIRO_OPERATOR_OVER);
  cairo_scale(ctx,c->size.scale,c->size.scale);
  std::vector<double> stack;
  double opacity=1;
  for(std::size_t i=0;i<n;++i) {
    const auto& k=cmds[i];
    bool ok=true;
    if(k.kind==AILUNIA_ZUI_COMMAND_PUSH){
      stack.push_back(opacity);
      cairo_save(ctx);
      const float* t=k.transform;
      cairo_matrix_t m{t[0],t[1],t[2],t[3],t[4],t[5]};
      cairo_transform(ctx,&m);
      opacity*=std::clamp(k.opacity,0.f,1.f);
      if(k.flags&AILUNIA_ZUI_FLAG_HAS_CLIP){
        const float r=k.clip_radius;
        cairo_new_path(ctx);
        soft5::rounded(ctx,k.clip,{r,r,r,r});
        cairo_clip(ctx);
      }
      if(k.reserved!=0)ok=false;
    } else if(k.kind==AILUNIA_ZUI_COMMAND_POP){
      if(stack.empty())ok=false;
      else{
        opacity=stack.back();
        stack.pop_back();
        cairo_restore(ctx);
      }
    } else {
      cairo_save(ctx);
      cairo_new_path(ctx);
      if(k.kind==AILUNIA_ZUI_COMMAND_GLYPHS){
        if(!k.glyph_page||k.glyph_page>c->atlas->pages.size())ok=false;
        else {
          auto* p=c->atlas->pages[k.glyph_page-1].get();
          ok=soft5::glyphs(ctx,k,quads,total,p,cairo_image_surface_get_format(p)==CAIRO_FORMAT_ARGB32,opacity);
        }
      }else if(k.kind==AILUNIA_ZUI_COMMAND_PICTURE||k.kind==AILUNIA_ZUI_COMMAND_ERASE){
        auto found=c->atlas->images.find(k.key);
        ok=found!=c->atlas->images.end() && soft5::picture(ctx,k,found->second.get(),opacity);
      }else ok=soft5::shape(ctx,k,quads,total,opacity);
      cairo_restore(ctx);
      ++frame->instances;
    }
    if(!ok||cairo_status(ctx)) {
      std::fprintf(stderr,"QA_SOFT failed kind=%u flags=%u reserved=%u status=%d index=%zu/%zu\n",k.kind,k.flags,k.reserved,int(cairo_status(ctx)),i,n);
      return AILUNIA_ZUI_ERROR_UNSUPPORTED;
    }
  }
  if(!stack.empty()){std::fprintf(stderr,"QA_SOFT failed unbalanced\n");return 3;}
  cr.reset();
  cairo_surface_flush(buffer->image.get());
  if(!soft_probe::good(buffer->image))return 2;
  wl_surface_attach(c->surface,buffer->proxy,0,0);
  if(wl_surface_get_version(c->surface)>=4)wl_surface_damage_buffer(c->surface,0,0,c->size.width,c->size.height);
  else wl_surface_damage(c->surface,0,0,INT32_MAX,INT32_MAX);
  wl_surface_commit(c->surface);
  buffer->busy=true;
  frame->drawn=1;frame->draws=frame->instances;
  if(c->passive){
    for(size_t i=0;i<n;i++)if(cmds[i].kind==AILUNIA_ZUI_COMMAND_PICTURE)c->atlas->images.erase(cmds[i].key);
  }
  c->last=ailunia_zui_now_ns();
  c->cpu+=c->last-start;
  c->writes+=uint64_t(c->size.width)*c->size.height;
  if(!c->draws++)std::fprintf(stderr,"QA_SOFT first width=%u height=%u ops=%zu quads=%zu time_ns=%lu\n",c->size.width,c->size.height,n,total,c->last-start);
  return 0;
}
}
