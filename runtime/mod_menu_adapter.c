// One checked XCX DE 2.0.0 Online-child adapter; all guest access is synchronous on its original thread.
#include "hooks.h"
#include "host.h"
#include "mod_menu.h"
#include "test_hooks.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#if __has_include("mod_menu_config.h")
#include "mod_menu_config.h"
#else
#define MOD_MENU_HOOKS 0
#endif
extern const char rt_game_name[];
#define MAIN 0x7000000000ull
static atomic_flag init_lock=ATOMIC_FLAG_INIT;
static atomic_uintptr_t storage;
// Eight parent descriptors, the five Online children and up to two rows of ours, two copied ASCII captions and two
// stand-in message words, process lifetime. The rows of ours: the registered mod page's (MOD_ROW, a child index), then
// the runtime's own (mod_menu_runtime_row: RUNTIME_ROW). A block is built for one set of rows; another set gets a new one.
#define PARENTS_SIZE (8*0x30)
#define CHILDREN_SIZE (7*0x30)
#define CAPTIONS (PARENTS_SIZE+CHILDREN_SIZE)
#define WORDS (CAPTIONS+2*48)
#define LAYOUT (WORDS+16)
#define BLOCK_SIZE (LAYOUT+16)
// The runtime's row runs the game's plain parent handler (main+0x838fcc, which answers every op but 3) with a `this`
// adjusted by one byte. No object of the game sits at an odd address, so the handler's hook (rt_mod_menu_row) knows
// the row by it and answers for it: op 0 shown, op 1 enabled (the list builder main+0x83a180 greys a row whose op 1 is
// false, main+0x66bf80, and its press guard main+0x83b998 refuses it with the game's own sound). The press itself is
// rt_mod_menu_select's. The adjustment is stored shifted left by one, bit 0 clear (not virtual).
#define RUNTIME_THIS 1
// The runtime row's op 1 as the list builder drew it (main+0x83a180 asks at main+0x83a348, returning to BUILDER_ASKS),
// -1 before a build. The row's answer can change while the list is open (co-op's range: its update runs under the
// open main menu, #687), so the press guard main+0x83b998 and rt_mod_menu_select take the drawn answer: a row drawn
// greyed is refused with the game's sound and a row drawn white is chosen. The next build asks again.
#define BUILDER_ASKS (MAIN+0x83a34c)
static atomic_int row_drawn=-1;
int rt_mod_menu_capable(void){return MOD_MENU_HOOKS&&!strcmp(rt_game_name,"2.0.0");}
static int readable(uint64_t p,uint64_t n){RtMemoryInfo i;return p&&n&&p<=UINT64_MAX-n&&!mem_query(p,&i)&&p>=i.base&&p-i.base<=i.size&&n<=i.size-(p-i.base)&&(i.perm&1);}
static int installed(uint64_t c,uint64_t block){return block&&readable(c,0x1568)&&LD64(c+0x10c0)==block&&LD32(c+0x10c8)==8;}
// The child index of a row of ours in a block, or -1: mod 0, runtime 1.
static int row_at(uint64_t b,int which){return b?(int)(int32_t)LD32(b+LAYOUT+4*which):-1;}
static int checked_originals(uint64_t c,uint64_t parents,uint64_t online,uint64_t children){
 const uint64_t cb[]={0x838324,0x838404,0x83851c,0x838604,0x8386e4};const unsigned ids[]={0x120d,0x14cf,0x120b,0x3bf,0x14d0};
 int ok=LD32(c+0x10c8)==8&&parents+5*0x30==online&&readable(parents,PARENTS_SIZE)&&readable(children,5*0x30)&&LD64(online)==MAIN+0x838fcc&&LD64(online+8)==0&&LD16(online+0x10)==0x1256&&LD64(online+0x18)==children&&LD32(online+0x20)==5&&LD8(online+0x28)==0;
 for(int j=0;j<5&&ok;++j)ok=LD64(children+j*0x30)==MAIN+cb[j]&&LD64(children+j*0x30+8)==0&&LD16(children+j*0x30+0x10)==ids[j];
 return ok;
}
void rt_mod_menu_install(uint64_t c){
 mod_menu_invalidate();atomic_store_explicit(&row_drawn,-1,memory_order_release);ModMenuEntry e;if(!rt_mod_menu_capable()||!readable(c,0x1568))return;
 int mod=mod_menu_snapshot(&e);const ModMenuRow *own=mod_menu_runtime_row_get();
 if(!mod&&!own)return;
 if(atomic_flag_test_and_set_explicit(&init_lock,memory_order_acquire))return;
 uint64_t b=atomic_load_explicit(&storage,memory_order_acquire);
 if(b&&((row_at(b,0)>=0)!=mod||(row_at(b,1)>=0)!=(own!=NULL)))b=0;   // another set of rows: another block
 if(!b){
  // The game's own table (checked as before), held by the menu now or replaced by an earlier block of ours.
  uint64_t parents=MAIN+0x2763140,online=MAIN+0x2763230,children=MAIN+0x2762e10,held=LD64(c+0x10c0);
  uint64_t earlier=atomic_load_explicit(&storage,memory_order_acquire);
  if((held==parents||(earlier&&held==earlier))&&checked_originals(c,parents,online,children)){void *owned=mem_kernel_alloc(BLOCK_SIZE,16);if(owned){
   b=(uint64_t)(uintptr_t)owned;memcpy(owned,(void*)(uintptr_t)parents,PARENTS_SIZE);memcpy((char*)owned+PARENTS_SIZE,(void*)(uintptr_t)children,5*0x30);
   int n=5,mod_at=-1,own_at=-1;
   if(mod){mod_at=n++;uint64_t row=b+PARENTS_SIZE+mod_at*0x30;ST64(row,MAIN+0x838fcc);ST16(row+0x10,0x1256);memcpy((void*)(uintptr_t)(b+CAPTIONS),e.label,strlen(e.label)+1);ST64(b+WORDS,1);}
   if(own){own_at=n++;uint64_t row=b+PARENTS_SIZE+own_at*0x30;ST64(row,MAIN+0x838fcc);ST64(row+8,RUNTIME_THIS<<1);ST16(row+0x10,0x1256);snprintf((char*)(uintptr_t)(b+CAPTIONS+48),48,"%s",own->label);ST64(b+WORDS+8,1);}
   ST32(b+LAYOUT,(uint32_t)mod_at);ST32(b+LAYOUT+4,(uint32_t)own_at);
   ST64(b+5*0x30+0x18,b+PARENTS_SIZE);ST32(b+5*0x30+0x20,(uint32_t)n);
   atomic_store_explicit(&storage,(uintptr_t)b,memory_order_release);rt_log("mods menu: owned Online child descriptors ready (%d rows)",n);}}
 }
 if(b){ST64(c+0x10c0,b);rt_log("mods menu: installed %s Online row%s",row_at(b,0)>=0&&row_at(b,1)>=0?"two extra":"an extra",row_at(b,0)>=0&&row_at(b,1)>=0?"s":"");}
 atomic_flag_clear_explicit(&init_lock,memory_order_release);
}
uint64_t rt_mod_menu_message(uint64_t view,uint64_t level,uint64_t span,uint64_t offset,uint64_t original){
 uint64_t b=atomic_load_explicit(&storage,memory_order_acquire);
 if(level!=1||!installed(view-0x98,b)||LD32(view-0x98+0x1108)!=5||span!=b+5*0x30+0x18)return original;
 for(int which=0;which<2;++which)if(row_at(b,which)>=0&&offset==(uint64_t)row_at(b,which)*0x30)return b+WORDS+8*which;
 return original;
}
uint64_t rt_mod_menu_label(uint64_t view,uint64_t level,uint64_t visible,uint64_t message){
 uint64_t b=atomic_load_explicit(&storage,memory_order_acquire),c=view-0x98;
 if(level!=1||visible>=9||!installed(c,b)||LD32(c+0x1108)!=5)return 0;
 for(int which=0;which<2;++which){
  if(row_at(b,which)<0)continue;
  if(message!=b+WORDS+8*which&&(visible>=LD32(c+0x1188)||(int)LD32(c+0x1160+visible*4)!=row_at(b,which)))continue;
  // The game menu reader (test hook) logs what the row shows; the label setter has just recorded the placeholder.
  if(TEST_HOOKS_ON())game_menu_label_text((uint32_t)level,(uint32_t)visible,(const char*)(uintptr_t)(b+CAPTIONS+48*which));
  return b+CAPTIONS+48*which;
 }
 return 0;
}
int rt_mod_menu_select(uint64_t c){
 uint64_t b=atomic_load_explicit(&storage,memory_order_acquire);
 if(!installed(c,b)||LD32(c+0x10b0)!=3||LD32(c+0xda8)!=1||LD32(c+0x1108)!=5)return 0;
 unsigned visible=LD32(c+0x1190);if(visible>=9||visible>=LD32(c+0x1188))return 0;
 for(int which=0;which<2;++which){
  int at=row_at(b,which);
  if(at<0||LD64(c+0x1198)!=b+PARENTS_SIZE+at*0x30||(int)LD32(c+0x1160+visible*4)!=at)continue;
  // Installed synthetic rows never fall into the original guest action lifecycle, even after owner loss. The game's
  // guard (main+0x83b998) has asked the row's op 1 before this and refused a greyed row with its own sound.
  if(which==0){int accepted=mod_menu_request();rt_log("mods menu: requested registered page (%s)",accepted?"accepted":"unavailable");}
  else{const ModMenuRow *own=mod_menu_runtime_row_get();int drawn=atomic_load_explicit(&row_drawn,memory_order_acquire);
   if(own&&(drawn>=0?drawn:(!own->enabled||own->enabled()))&&own->choose)own->choose();rt_log("mods menu: chose the runtime's row");}
  return 1;
 }
 return 0;
}
// The plain parent handler main+0x838fcc (hook at its entry): the runtime's row, known by its odd `this`, gets its
// callbacks' answers to ops 0 and 1 (its press is rt_mod_menu_select's); every other row the handler's own. 1 when
// answered, in x0.
int rt_mod_menu_row(Cpu *c){
 if(!(c->x[0]&1))return 0;
 const ModMenuRow *own=mod_menu_runtime_row_get();unsigned op=(unsigned)c->x[1];
 int yes=op!=3;
 if(own){
  if(op==0)yes=!own->shown||own->shown();
  else if(op==1){
   if(c->x[30]==BUILDER_ASKS){yes=!own->enabled||own->enabled();atomic_store_explicit(&row_drawn,yes,memory_order_release);}
   else{int drawn=atomic_load_explicit(&row_drawn,memory_order_acquire);yes=drawn>=0?drawn:(!own->enabled||own->enabled());}
  }
 }
 c->x[0]=(uint64_t)yes;return 1;
}
void rt_mod_menu_invalidate(void){mod_menu_invalidate();}
