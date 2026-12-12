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
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>
#include <string>
#include <string_view>
#include <limits>
#include <new>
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
  if(!d || !good(bitmap))return false;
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
static bool validSize(ailunia_zui_size s) {
  return valid(s.width,s.height) && std::isfinite(s.scale) && s.scale>0;
}
static bool same(ailunia_zui_size a,ailunia_zui_size b) {
  return a.width==b.width && a.height==b.height && a.scale==b.scale;
}
struct Picture {
  Image image{nullptr,cairo_surface_destroy};
  std::size_t refs=0;
  std::uint64_t used=0;
  bool repeat=false;
};
struct NameHash {
  using is_transparent=void;
  std::size_t operator()(std::string_view k) const noexcept {
    return std::hash<std::string_view>{}(k);
  }
};
struct Atlas {
  wl_shm* shm=nullptr;
  std::uint64_t generation=0;
  // References to values remain valid across unordered_map rehashes.
  std::unordered_map<std::string,Picture,NameHash,std::equal_to<>> images;
  std::vector<Image> pages;
  std::uint64_t serial=0,pictureBytes=0,glyphBytes=0;
  std::uint64_t mapped=0,busy=0,peakMapped=0,peakBusy=0;
  std::uint64_t uploads=0,uploadedBytes=0,uploadNs=0,evictions=0;
  void trim(std::uint64_t budget) {
    for(auto it=images.begin();it!=images.end() && pictureBytes>budget;) {
      if(it->second.refs!=0) {++it;continue;}
      pictureBytes-=bytes(it->second.image);
      it=images.erase(it);
      ++evictions;
    }
  }
  ~Atlas() {
    std::fprintf(stderr,"QA_SOFT atlas gen=%lu pictures_bytes=%lu glyphs_bytes=%lu uploads=%lu uploaded_bytes=%lu upload_ns=%lu evicted=%lu shm_peak_mapped=%lu shm_peak_busy=%lu\n",
      generation,pictureBytes,glyphBytes,uploads,uploadedBytes,uploadNs,evictions,peakMapped,peakBusy);
    if(shm)wl_shm_destroy(shm);
  }
};
static std::unordered_map<wl_display*,std::weak_ptr<Atlas>> shared;
static std::uint64_t next=1;
static void global(void* data, wl_registry* reg, std::uint32_t name,const char* iface,std::uint32_t) {
  auto& atlas=*static_cast<Atlas*>(data);
  if(!atlas.shm && !std::strcmp(iface,wl_shm_interface.name)) {
    atlas.shm=static_cast<wl_shm*>(wl_registry_bind(reg,name,&wl_shm_interface,1));
    static const wl_shm_listener caps{[](void*,wl_shm*,std::uint32_t){}};
    if(atlas.shm && wl_shm_add_listener(atlas.shm,&caps,nullptr)!=0) {
      wl_shm_destroy(atlas.shm);
      atlas.shm=nullptr;
    }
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
  ailunia_zui* owner=nullptr;
  static void release(void*,wl_buffer*);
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
  using Buffer=soft_probe::Buffer;
  using Picture=soft_probe::Picture;
  wl_surface* surface{};
  ailunia_zui_size size{},committed{};
  bool passive=false;
  std::shared_ptr<soft_probe::Atlas> atlas;
  std::vector<std::unique_ptr<Buffer>> buffers;
  std::vector<Picture*> active,prepared;
  // At most four normal attachments, one emergency resize attachment, and
  // ONE fully painted, uncommitted replacement. All are charged as SHM.
  Buffer* ready=nullptr;
  std::uint64_t last=0,draws=0,submitNs=0,writes=0,peak=0,mapped=0,busy=0;
  std::uint64_t queuedAt=0;
  bool reportedWait=false;
  std::uint64_t deferred=0,delivered=0,superseded=0,cancelled=0,failures=0;
  std::uint64_t uploadCount=0,uploadBytes=0,releaseCount=0;
  int prepareError=0;

  static void unpin(std::vector<Picture*>& refs) {
    for(auto* p:refs)--p->refs;
    refs.clear();
  }
  void prepare(Picture& p) {
    if(std::find(prepared.begin(),prepared.end(),&p)==prepared.end()) {
      prepared.push_back(&p);
      ++p.refs;
    }
  }
  void finish(std::uint64_t serial) {
    // Keep only keys used by the completed draw. A hit during preparation
    // is protected even if another seat closes before we submit.
    std::erase_if(prepared,[serial](Picture* p){
      if(p->used==serial)return false;
      --p->refs;
      return true;
    });
    unpin(active);
    active.swap(prepared);
  }
  void prune(bool idle) {
    std::erase_if(buffers,[this,idle](const auto& p){
      if(p->busy || p.get()==ready)return false;
      if(!idle && p->w==size.width && p->h==size.height)return false;
      mapped-=p->length;
      atlas->mapped-=p->length;
      return true;
    });
  }
  Buffer* back(bool& wait) {
    // Drop old extents before returning a same-size spare, including while
    // the bar is active and will never reach the idle maintenance interval.
    prune(false);
    std::size_t inUse=0;
    Buffer* spare=nullptr;
    for(auto& p:buffers) {
      if(p->busy)++inUse;
      else if(!spare)spare=p.get();
    }
    wait=inUse>=4 && soft_probe::same(size,committed);
    if(!wait && inUse>=5)return nullptr;
    if(ready) {
      spare=std::exchange(ready,nullptr);
      ++superseded;
    }
    if(spare)return spare;
    // A different extent cannot safely reuse the previous viewport. Permit
    // one immediate resize, then fail visibly if no buffer has been released.
    if(buffers.size()>=6)return nullptr;
    auto p=std::make_unique<Buffer>();
    p->owner=this;
    if(!p->init(atlas->shm,size.width,size.height))return nullptr;
    buffers.push_back(std::move(p));
    auto* b=buffers.back().get();
    mapped+=b->length;
    atlas->mapped+=b->length;
    peak=std::max(peak,mapped);
    atlas->peakMapped=std::max(atlas->peakMapped,atlas->mapped);
    return b;
  }
  void present(Buffer& b) {
    wl_surface_attach(surface,b.proxy,0,0);
    if(wl_surface_get_version(surface)>=4)wl_surface_damage_buffer(surface,0,0,b.w,b.h);
    else wl_surface_damage(surface,0,0,INT32_MAX,INT32_MAX);
    wl_surface_commit(surface);
    b.busy=true;
    busy+=b.length;
    atlas->busy+=b.length;
    atlas->peakBusy=std::max(atlas->peakBusy,atlas->busy);
    committed=size;
    last=ailunia_zui_now_ns();
    ++draws;
  }
  void released(Buffer& b) {
    b.busy=false;
    busy-=b.length;
    atlas->busy-=b.length;
    ++releaseCount;
    if(ready) {
      // No callback or application-owned command pointer is retained. Resize
      // cancels pending pixels, so this attach has the committed crop/extent.
      auto* p=std::exchange(ready,nullptr);
      present(*p);
      ++delivered;
    }
    // The callback data may be destroyed below. Never touch it afterwards.
    if(b.w!=size.width || b.h!=size.height || !last || buffers.size()>4) {
      mapped-=b.length;
      atlas->mapped-=b.length;
      std::erase_if(buffers,[ptr=&b](const auto& p){return p.get()==ptr;});
    }
  }
};
void soft_probe::Buffer::release(void* data,wl_buffer*) {
  auto* buffer=static_cast<Buffer*>(data);
  buffer->owner->released(*buffer);
}
static std::vector<ailunia_zui*> handles;

static int report(ailunia_zui* c,const char* where,int status,bool preparation=false) {
  if(c) {
    ++c->failures;
    if(preparation)c->prepareError=status;
  }
  std::fprintf(stderr,"QA_SOFT failed %s status=%d width=%u height=%u\n",where,status,
               c?c->size.width:0,c?c->size.height:0);
  return status;
}

static int upload(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data,bool repeat) try {
  const auto start=ailunia_zui_now_ns();
  if(!c||!key||!*key||!data||!soft_probe::valid(w,h)||
     (repeat&&std::strlen(key)>=sizeof(ailunia_zui_command::key)))
    return report(c,"picture inputs",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT,true);
  auto img=soft_probe::blank(w,h);
  if(!soft_probe::write(img,0,0,w,h,data,w*4))
    return report(c,"picture write",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY,true);
  auto& a=*c->atlas;
  auto& picture=a.images[key];
  a.pictureBytes-=soft_probe::bytes(picture.image);
  picture.image=std::move(img);
  picture.repeat=repeat;
  a.pictureBytes+=soft_probe::bytes(picture.image);
  c->prepare(picture);
  ++a.uploads;
  ++c->uploadCount;
  c->uploadBytes+=soft_probe::bytes(picture.image);
  a.uploadedBytes+=soft_probe::bytes(picture.image);
  a.uploadNs+=ailunia_zui_now_ns()-start;
  return AILUNIA_ZUI_OK;
} catch(const std::bad_alloc&) {
  return report(c,"picture allocation",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY,true);
}

extern "C" {
const char* ailunia_zui_version(){return "0.3.0-local-cpu-probe-6";}
const char* ailunia_zui_zui_version(){return "CPU-PROBE";}
std::uint32_t ailunia_zui_abi_version(){return AILUNIA_ZUI_ABI_VERSION;}
std::uint64_t ailunia_zui_now_ns(){
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
ailunia_zui* ailunia_zui_create(const ailunia_zui_surface* surface,ailunia_zui_size size,int32_t* err) try {
  if(err)*err=AILUNIA_ZUI_ERROR_UNAVAILABLE;
  if(!surface||!surface->surface||!surface->display||!soft_probe::validSize(size)){
    const auto rc=report(nullptr,"create inputs",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT);
    if(err)*err=rc;
    return nullptr;
  }
  auto a=soft_probe::getAtlas(static_cast<wl_display*>(surface->display));
  if(!a){
    report(nullptr,"shm binding",AILUNIA_ZUI_ERROR_UNAVAILABLE);
    return nullptr;
  }
  auto c=std::make_unique<ailunia_zui>();
  c->atlas=std::move(a);
  c->surface=static_cast<wl_surface*>(surface->surface);
  c->size=size;
  handles.push_back(c.get());
  if(err)*err=AILUNIA_ZUI_OK;
  std::fprintf(stderr,"QA_SOFT created width=%u height=%u scale=%.3f\n",size.width,size.height,size.scale);
  return c.release();
} catch(const std::bad_alloc&) {
  const auto rc=report(nullptr,"create allocation",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY);
  if(err)*err=rc;
  return nullptr;
}

void ailunia_zui_destroy(ailunia_zui* c){
  if(!c)return;
  if(c->ready)++c->cancelled;
  std::fprintf(stderr,"QA_SOFT done width=%u height=%u frames=%lu ns=%lu pixels=%lu high=%lu\n",
               c->size.width,c->size.height,c->draws,c->submitNs,c->writes,c->peak);
  std::fprintf(stderr,"QA_SOFT lifetime gen=%lu width=%u height=%u uploads=%lu uploaded_bytes=%lu releases=%lu deferred=%lu delivered=%lu superseded=%lu cancelled=%lu failures=%lu closing_mapped=%lu closing_busy=%lu\n",
               c->atlas->generation,c->size.width,c->size.height,c->uploadCount,c->uploadBytes,c->releaseCount,
               c->deferred,c->delivered,c->superseded,c->cancelled,c->failures,c->mapped,c->busy);
  ailunia_zui::unpin(c->active);
  ailunia_zui::unpin(c->prepared);
  c->atlas->trim(0);
  // The compositor may retain the last committed image after client teardown.
  // These counters are client mappings, not the compositor's RSS.
  c->atlas->mapped-=c->mapped;
  c->atlas->busy-=c->busy;
  std::erase(handles,c);
  delete c;
  std::erase_if(soft_probe::shared,[](const auto& it){return it.second.expired();});
}
uint64_t ailunia_zui_atlas_generation(const ailunia_zui* c){return c?c->atlas->generation:0;}
int32_t ailunia_zui_uses_lavapipe(const ailunia_zui*){return 0;}
int32_t ailunia_zui_resize(ailunia_zui* c,ailunia_zui_size size){
  if(!c||!soft_probe::validSize(size))return report(c,"resize",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT);
  if(c->ready && !soft_probe::same(size,c->size)){
    ++c->cancelled;
    c->ready=nullptr;
  }
  c->size=size;
  c->prune(false);
  return AILUNIA_ZUI_OK;
}
int32_t ailunia_zui_picture(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  return upload(c,key,w,h,data,false);
}
int32_t ailunia_zui_picture_exact(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  return upload(c,key,w,h,data,false);
}
int32_t ailunia_zui_picture_repeat(ailunia_zui* c,const char* key,uint32_t w,uint32_t h,const uint8_t* data){
  return upload(c,key,w,h,data,true);
}
void ailunia_zui_picture_drop(ailunia_zui* c,const char* key){
  if(!c||!key)return;
  auto& a=*c->atlas;
  auto it=a.images.find(std::string_view(key));
  if(it==a.images.end())return;
  // Explicit drop invalidates the key on every handle. Already painted SHM
  // frames, including a ready replacement, no longer depend on its surface.
  for(auto* h:handles)if(h->atlas==c->atlas){
    std::erase(h->prepared,&it->second);
    std::erase(h->active,&it->second);
  }
  a.pictureBytes-=soft_probe::bytes(it->second.image);
  a.images.erase(it);
}
int32_t ailunia_zui_picture_present(ailunia_zui* c,const char* key) try {
  if(!c||!key)return report(c,"picture lookup",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT,true);
  auto it=c->atlas->images.find(std::string_view(key));
  if(it==c->atlas->images.end())return 0;
  c->prepare(it->second);
  return 1;
} catch(const std::bad_alloc&) {
  return report(c,"picture reservation",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY,true);
}
void ailunia_zui_picture_trim(ailunia_zui* c,uint64_t budget){
  if(c)c->atlas->trim(budget);
}
void ailunia_zui_set_idle_release(ailunia_zui* c,int allow){if(c)c->passive=allow!=0;}
void ailunia_zui_trim_idle(){
  const auto t=ailunia_zui_now_ns();
  for(auto* c:handles) {
    if(c->ready) {
      if(!c->reportedWait && t-c->queuedAt>=2000000000ULL) {
        // Keep pending pixels intact. A compositor may defer release while
        // hidden, so expose the wait separately from actual drawing failures.
        c->reportedWait=true;
        std::fprintf(stderr,"QA_SOFT waiting width=%u height=%u queued_ns=%lu mapped=%lu busy=%lu\n",
                     c->size.width,c->size.height,t-c->queuedAt,c->mapped,c->busy);
      }
      continue;
    }
    if(!c->last || t-c->last<2000000000ULL)continue;
    c->prune(true);
    if(c->passive) {
      // A wallpaper may upload two full images while fading. Keep them
      // during the transition and retire them only when this seat sleeps.
      ailunia_zui::unpin(c->active);
      c->atlas->trim(0);
      std::fprintf(stderr,"QA_SOFT idle gen=%lu width=%u height=%u seat_mapped=%lu seat_busy=%lu display_mapped=%lu display_busy=%lu pictures_bytes=%lu glyphs_bytes=%lu uploads=%lu\n",
                   c->atlas->generation,c->size.width,c->size.height,c->mapped,c->busy,
                   c->atlas->mapped,c->atlas->busy,c->atlas->pictureBytes,c->atlas->glyphBytes,c->atlas->uploads);
    }
    c->last=0;
  }
}
void ailunia_zui_memory_info(ailunia_zui* c,ailunia_zui_memory* out){
  if(!out)return;
  *out={};
  if(!c)return;
  // Per-surface allocations include the optional queued SHM buffer. Pictures
  // and glyphs are display-wide; sum them only once per atlas generation.
  out->swapchain=c->mapped;
  out->images=static_cast<uint32_t>(c->buffers.size());
  out->glyphs=c->atlas->glyphBytes;
  out->pictures=c->atlas->pictureBytes;
  out->chunks=static_cast<uint32_t>(c->atlas->images.size()+c->atlas->pages.size());
}
int32_t ailunia_zui_glyph_page(ailunia_zui* c,int colored,uint32_t* out) try {
  if(!c||!out)return report(c,"glyph page inputs",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT,true);
  auto p=soft_probe::blank(1024,1024,colored!=0);
  if(!soft_probe::good(p))return report(c,"glyph page",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY,true);
  c->atlas->pages.push_back(std::move(p));
  c->atlas->glyphBytes+=soft_probe::bytes(c->atlas->pages.back());
  *out=static_cast<uint32_t>(c->atlas->pages.size());
  return AILUNIA_ZUI_OK;
} catch(const std::bad_alloc&) {
  return report(c,"glyph page allocation",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY,true);
}
void ailunia_zui_glyph_update(ailunia_zui* c,uint32_t id,uint32_t x,uint32_t y,uint32_t w,uint32_t h,const uint8_t* src,uint32_t row){
  if(!c||!id||id>c->atlas->pages.size()||!soft_probe::write(c->atlas->pages[id-1],x,y,w,h,src,row))
    report(c,"glyph update",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT,true);
}

int32_t ailunia_zui_submit(ailunia_zui* c,uint64_t,const ailunia_zui_command* cmds,size_t n,
                          const ailunia_zui_quad* quads,size_t total,ailunia_zui_color bg,ailunia_zui_frame* output) try {
  ailunia_zui_frame scratch{};
  auto* frame=output?output:&scratch;
  *frame={};
  if(!c || (!cmds&&n) || (!quads&&total) || !soft5::shape_detail::finiteColor(bg))
    return report(c,"submit inputs",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT);
  auto fail=[&](const char* where,int rc) {
    *frame={};
    ailunia_zui::unpin(c->prepared);
    return report(c,where,rc);
  };
  if(c->prepareError)return fail("frame preparation",std::exchange(c->prepareError,0));
  const auto start=ailunia_zui_now_ns();
  bool wait=false;
  const bool replacing=c->ready!=nullptr;
  auto* buffer=c->back(wait);
  if(!buffer)return fail("buffer",AILUNIA_ZUI_ERROR_UNAVAILABLE);
  const auto serial=++c->atlas->serial;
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
      const float* t=k.transform;
      if((k.flags & ~AILUNIA_ZUI_FLAG_HAS_CLIP) || k.reserved || !std::isfinite(k.opacity) ||
         !std::all_of(t,t+6,[](float f){return std::isfinite(f);}) ||
         ((k.flags & AILUNIA_ZUI_FLAG_HAS_CLIP) &&
          (!std::isfinite(k.clip_radius) || !soft5::shape_detail::finiteBox(k.clip)))) {
        ok=false;
      } else {
        stack.push_back(opacity);
        cairo_save(ctx);
        cairo_matrix_t m{t[0],t[1],t[2],t[3],t[4],t[5]};
        cairo_transform(ctx,&m);
        opacity*=std::clamp(k.opacity,0.f,1.f);
        if(k.flags&AILUNIA_ZUI_FLAG_HAS_CLIP){
          const float r=k.clip_radius;
          cairo_new_path(ctx);
          soft5::rounded(ctx,k.clip,{r,r,r,r});
          cairo_clip(ctx);
        }
      }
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
        if(!std::memchr(k.key,0,sizeof(k.key)))ok=false;
        else {
          auto found=c->atlas->images.find(std::string_view(k.key));
          ok=found!=c->atlas->images.end() && found->second.repeat==(k.fit==AILUNIA_ZUI_FIT_REPEAT);
          if(ok) {
            auto& p=found->second;
            c->prepare(p);
            p.used=serial;
            ok=soft5::picture(ctx,k,p.image.get(),opacity);
          }
        }
      }else ok=soft5::shape(ctx,k,quads,total,opacity);
      cairo_restore(ctx);
      ++frame->instances;
    }
    if(!ok||cairo_status(ctx)) {
      std::fprintf(stderr,"QA_SOFT failed kind=%u flags=%u reserved=%u status=%d index=%zu/%zu\n",
                   k.kind,k.flags,k.reserved,int(cairo_status(ctx)),i,n);
      return fail("command",AILUNIA_ZUI_ERROR_UNSUPPORTED);
    }
  }
  if(!stack.empty())return fail("unbalanced",AILUNIA_ZUI_ERROR_INVALID_ARGUMENT);
  if(cairo_status(ctx)!=CAIRO_STATUS_SUCCESS)return fail("context",AILUNIA_ZUI_ERROR_UNAVAILABLE);
  cr.reset();
  cairo_surface_flush(buffer->image.get());
  if(!soft_probe::good(buffer->image))return fail("image flush",AILUNIA_ZUI_ERROR_UNAVAILABLE);
  c->finish(serial);
  frame->draws=frame->instances;
  if(wait) {
    // The caller commits callback-only state when drawn==0. Returning more=1
    // would spin four times without dispatching a single wl_buffer.release.
    c->ready=buffer;
    if(!replacing) {
      c->queuedAt=start;
      c->reportedWait=false;
    }
    ++c->deferred;
  } else {
    c->present(*buffer);
    frame->drawn=1;
  }
  const auto elapsed=ailunia_zui_now_ns()-start;
  c->submitNs+=elapsed;
  c->writes+=uint64_t(c->size.width)*c->size.height;
  if(frame->drawn && c->draws==1)
    std::fprintf(stderr,"QA_SOFT first width=%u height=%u ops=%zu quads=%zu time_ns=%lu\n",
                 c->size.width,c->size.height,n,total,elapsed);
  return AILUNIA_ZUI_OK;
} catch(const std::bad_alloc&) {
  if(output)*output={};
  if(c)ailunia_zui::unpin(c->prepared);
  return report(c,"frame allocation",AILUNIA_ZUI_ERROR_OUT_OF_MEMORY);
}
}
