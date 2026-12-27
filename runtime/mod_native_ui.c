#include "host.h"
#include "message_text.h"
#include "mod_native_ui.h"
#include "mod_settings.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static atomic_flag guard=ATOMIC_FLAG_INIT;static int toast_waiting;
static int wait_open;static unsigned wait_number; // the answer wait, see mod_native_ui_begin
static ModNativeUi registered;static int supported;static uint64_t epoch=1;
static int screen_open; // the adapter has the details screen up; the lock guards it
static void (*wake)(void);
static void lock(void){while(atomic_flag_test_and_set_explicit(&guard,memory_order_acquire)){};}
static void unlock(void){atomic_flag_clear_explicit(&guard,memory_order_release);}
void mod_native_ui_set_wake(void (*callback)(void)){lock();wake=callback;unlock();}
void mod_native_ui_reset(void){lock();toast_waiting=0;screen_open=0;wait_open=0;registered=(ModNativeUi){0};supported=0;if(epoch!=UINT64_MAX)++epoch;unlock();}
void mod_native_ui_support(int yes){lock();supported=epoch==UINT64_MAX?-1:yes;unlock();}
// The registry lock is held. The first request sets the owner; anything after it is "full".
static const char *install(const ModNativeUi *r){
    if(!supported)return "unsupported";
    if(supported<0)return "unavailable";
    if(registered.owner[0])return "full";
    registered=*r;registered.epoch=epoch;
    return NULL;
}
static int healthy(const ModNativeUi *r){return mod_ui_loaded(r->owner,NULL);}
int mod_native_ui_confirm_text(unsigned option,const char *text){
    if(option>=MOD_NATIVE_ACTIONS)return 0;
    lock();ModNativeUi r=registered;int ok=supported>0&&r.epoch==epoch;
    unsigned wait=wait_open&&(option==MOD_NATIVE_CREATE_PRIVATE||option==MOD_NATIVE_PLAY_PRIVATE)?wait_number:0; // the wait this card's action answers
    unlock();
    if(!ok||!(r.features&MOD_NATIVE_ADDON)||!r.owner[0]||!r.action[option][0]||!healthy(&r))return 0;
    // An owner that faulted or stopped never gets the action; the screen stays inert instead.
    if(!mod_ui_native_intent_submit(r.owner,r.action[option],wait,text))return 0;
    lock();void (*notify)(void)=wake;unlock();if(notify)notify();return 1;
}
int mod_native_ui_confirm(unsigned option){return mod_native_ui_confirm_text(option,NULL);}
_Static_assert(sizeof((ModIntent *)0)->text>ONLINE_ADDON_PASSCODE_MAX,"an intent carries a whole passcode");
int mod_native_ui_passcode_valid(const char *passcode){
    size_t n=passcode?strlen(passcode):0;if(!n||n>ONLINE_ADDON_PASSCODE_MAX)return 0;
    for(size_t i=0;i<n;++i){char c=passcode[i];if(!((c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='-'))return 0;}
    return 1;
}
static atomic_uint answer;static char reported[MESSAGE_TEXT_BYTES+1]; // a mod's ASCII text or the add-on's UTF-8 one
static ModNativeDetails details_now={.mode=ONLINE_ADDON_MODE_DEFAULT}; // what the last OK report with details holds; the lock guards it
static void clear_details(void){details_now=(ModNativeDetails){.mode=ONLINE_ADDON_MODE_DEFAULT,.version=details_now.version+1};}
// One answer per wait. mod_native_ui_begin opens a wait with a new number; the lock is held for everything below. A report settles the
// wait only while it is open and unanswered, and only when it names that wait's number. A report with wait 0 is refused.
static int takes_answer(unsigned wait){return wait&&wait_open&&wait==wait_number&&atomic_load(&answer)==MOD_NATIVE_PENDING;}
int mod_native_ui_text_valid(const char *text){return message_text_valid(text);}
unsigned mod_native_ui_begin(void){
    lock();reported[0]=0;clear_details();if(++wait_number==0)wait_number=1;wait_open=1;atomic_store(&answer,MOD_NATIVE_PENDING);unsigned n=wait_number;unlock();return n;
}
unsigned mod_native_ui_end(void){lock();wait_open=0;unsigned r=atomic_load(&answer);unlock();return r;}
int mod_native_ui_report_message(const char *owner,unsigned wait,unsigned status,const char *text){
    if(status!=MOD_NATIVE_OK&&status!=MOD_NATIVE_FAILED)return 0;
    if(text&&(status!=MOD_NATIVE_FAILED||!message_text_valid(text)))return 0; // a text explains a failure
    lock();int ok=supported>0&&registered.epoch==epoch&&registered.owner[0]&&!strcmp(registered.owner,owner)&&takes_answer(wait);
    if(ok){if(text)snprintf(reported,sizeof reported,"%s",text);else reported[0]=0;atomic_store(&answer,status);} // the text first: the status publishes it
    unlock();
    return ok;
}
static int details_valid(const OnlineAddonDetails *d){
    return d&&(!d->passcode||mod_native_ui_passcode_valid(d->passcode))&&d->mode>=ONLINE_ADDON_MODE_DEFAULT&&d->mode<=ONLINE_ADDON_MODE_IN_SQUAD&&
           (!d->field||message_text_utf8_valid(d->field,ONLINE_ADDON_FIELD_BYTES,0,ONLINE_ADDON_FIELD_MAX))&&
           (!d->label||message_text_utf8_valid(d->label,ONLINE_ADDON_LABEL_BYTES,0,0))&&
           (!d->status||message_text_short_valid(d->status,ONLINE_ADDON_STATUS_MAX));
}
// The lock is held and the wait takes this answer: the details first, the status publishes them.
static void settle_details(const OnlineAddonDetails *d){
    clear_details();
    snprintf(details_now.passcode,sizeof details_now.passcode,"%s",d->passcode?d->passcode:"");snprintf(details_now.field,sizeof details_now.field,"%s",d->field?d->field:"");
    snprintf(details_now.label,sizeof details_now.label,"%s",d->label?d->label:"");snprintf(details_now.status,sizeof details_now.status,"%s",d->status?d->status:"");
    details_now.mode=d->mode;reported[0]=0;atomic_store(&answer,MOD_NATIVE_OK);
}
int mod_native_ui_report_details(const char *owner,unsigned wait,const OnlineAddonDetails *d){
    if(!details_valid(d))return 0;
    lock();int ok=supported>0&&registered.epoch==epoch&&registered.owner[0]&&!strcmp(registered.owner,owner)&&(registered.features&MOD_NATIVE_DETAILS)&&takes_answer(wait);
    if(ok)settle_details(d);
    unlock();return ok;
}
static int has_details_screen(void){const OnlineAddon *a=online_addon();return a&&(a->flags&ONLINE_ADDON_DETAILS);}
int mod_native_ui_addon_report_details(unsigned wait,const OnlineAddonDetails *d){
    if(!details_valid(d)||!has_details_screen())return 0;
    lock();int ok=takes_answer(wait);if(ok)settle_details(d);unlock();return ok;
}
int online_addon_report_details(unsigned wait,const OnlineAddonDetails *d){return mod_native_ui_addon_report_details(wait,d);}
void mod_native_ui_details_screen(int open){lock();screen_open=open!=0;unlock();}
// 0 while no screen is open: during the wait the status would be wiped when the report settles, and after the screen closes nobody reads it.
static int set_status(const char *status){lock();int ok=screen_open;if(ok){snprintf(details_now.status,sizeof details_now.status,"%s",status);details_now.version++;}unlock();return ok;}
int mod_native_ui_details_status(const char *owner,const char *status){
    if(!message_text_short_valid(status,ONLINE_ADDON_STATUS_MAX))return 0;
    lock();int ok=supported>0&&registered.epoch==epoch&&registered.owner[0]&&!strcmp(registered.owner,owner)&&(registered.features&MOD_NATIVE_DETAILS);unlock();
    return ok&&set_status(status);
}
int online_addon_details_status(const char *status){return message_text_short_valid(status,ONLINE_ADDON_STATUS_MAX)&&has_details_screen()&&set_status(status);}
void mod_native_ui_details(ModNativeDetails *out){lock();*out=details_now;unlock();}
static char session_passcode[ONLINE_ADDON_PASSCODE_MAX+1];static unsigned session_passcodes; // the add-on's, and how many it gave
void online_addon_session_passcode(const char *passcode){
    if(!passcode||(*passcode&&!mod_native_ui_passcode_valid(passcode)))return;
    lock();snprintf(session_passcode,sizeof session_passcode,"%s",passcode);++session_passcodes;unlock();
}
unsigned mod_native_ui_session_passcode(char *out,size_t cap){
    if(!cap)return 0;lock();snprintf(out,cap,"%s",session_passcode);unsigned n=session_passcodes;unlock();return n;
}
static char toast[MESSAGE_TOAST_BYTES+1]; // a mod's ASCII text or the add-on's UTF-8 one
int mod_native_ui_toast_valid(const char *text){return message_text_toast_valid(text);}
int mod_native_ui_toast(const char *owner,const char *text){
    if(!message_text_toast_valid(text))return 0;
    lock();int ok=supported>0&&registered.epoch==epoch&&registered.owner[0]&&!strcmp(registered.owner,owner)&&(registered.features&MOD_NATIVE_ADDON);
    if(ok){snprintf(toast,sizeof toast,"%s",text);toast_waiting=1;} // the latest request replaces one that has not been shown yet
    unlock();return ok;
}
// A native add-on's toast: no Lua owner, only a registered add-on (online_addon()).
int online_addon_toast(const char *text){
    if(!online_addon()||!message_text_utf8_valid(text,MESSAGE_TOAST_BYTES,0,0))return 0;
    lock();snprintf(toast,sizeof toast,"%s",text);toast_waiting=1;unlock();return 1;
}
int mod_native_ui_take_toast(char *out,size_t cap){
    if(!cap)return 0;lock();int had=toast_waiting;if(had){snprintf(out,cap,"%s",toast);toast_waiting=0;}unlock();return had;
}
unsigned mod_native_ui_result(void){return atomic_load(&answer);}
void mod_native_ui_message(char *out,size_t cap){if(!cap)return;lock();snprintf(out,cap,"%s",reported);unlock();}
void mod_native_ui_invalidate(void){lock();toast_waiting=0;if(epoch!=UINT64_MAX)++epoch;if(epoch==UINT64_MAX)supported=-1;unlock();}
// The add-on behind host.online.register_addon: one OnlineAddon goes to online_addon_register. Its handlers run on the game thread and hand
// the card to the mod's mapped action; the answer comes later through the mod's report calls (or mod_native_ui_addon_report), so they
// return 2 (pending).
static int addon_create(char *passcode,int cap){(void)cap;if(passcode)passcode[0]=0;return mod_native_ui_confirm(MOD_NATIVE_CREATE_PRIVATE)?2:0;}
static int addon_join(const char *code){return mod_native_ui_confirm_text(MOD_NATIVE_PLAY_PRIVATE,code&&*code?code:NULL)?2:0;}
static int addon_friends(void){return mod_native_ui_confirm(MOD_NATIVE_PLAY_WITH_FRIENDS)?2:0;}
static void addon_leave(void){if(!mod_native_ui_confirm(MOD_NATIVE_LEAVE))rt_log("native ui: the add-on's leave was dropped (no leave button, the queue is full, the mods restarted or the mod is gone)");}
static char addon_name[sizeof((ModNativeUi *)0)->owner]; // the package id; outlives the run (registered.owner is cleared by a reset)
static OnlineAddon addon;
// A refused add-on registration is taken back, owner and actions with it.
static void withdraw_addon(const ModNativeUi *r){
    lock();
    if(registered.owner[0]&&!strcmp(registered.owner,r->owner))registered=(ModNativeUi){0};
    unlock();
}
static void addon_start(void){if(!mod_native_ui_confirm(MOD_NATIVE_DETAILS_START))rt_log("native ui: the add-on's start was dropped (no start button, the queue is full, the mods restarted or the mod is gone)");}
const char *mod_native_ui_register_addon(const ModNativeUi *r){
    lock();const char *error=install(r);unlock();
    if(error)return error;
    if(online_addon()){withdraw_addon(r);return "refused";} // one add-on at a time: leave the first one's name alone
    static const unsigned bit[MOD_NATIVE_OPTIONS]={1u<<OPT_QUICK,1u<<OPT_FRIENDS,1u<<OPT_CREATE,1u<<OPT_PASSCODE};
    unsigned options=0;for(unsigned i=0;i<MOD_NATIVE_OPTIONS;++i)if(r->action[i][0])options|=bit[i];
    int details=(r->features&MOD_NATIVE_DETAILS)!=0;
    snprintf(addon_name,sizeof addon_name,"%s",r->owner);
    addon=(OnlineAddon){.size=sizeof addon,.name=addon_name,.options=options,.create=addon_create,.join=addon_join,.friends=addon_friends,.leave=addon_leave,
                        .flags=details?ONLINE_ADDON_DETAILS:0,.start=details&&r->action[MOD_NATIVE_DETAILS_START][0]?addon_start:NULL};
    if(!online_addon_register(&addon)){withdraw_addon(r);return "refused";}
    return NULL;
}
// An answer from a registered add-on, Lua or native: no Lua owner or epoch is involved. A text explains a failure, as for report_message.
int mod_native_ui_addon_report(unsigned wait,unsigned status,const char *text){
    if(status!=MOD_NATIVE_OK&&status!=MOD_NATIVE_FAILED)return 0;
    if(text&&(status!=MOD_NATIVE_FAILED||!message_text_utf8_valid(text,MESSAGE_TEXT_BYTES,1,0)))return 0;
    if(!online_addon())return 0;
    lock();int ok=takes_answer(wait);
    if(ok){if(text)snprintf(reported,sizeof reported,"%s",text);else reported[0]=0;atomic_store(&answer,status);}
    unlock();
    return ok;
}
// host.h: a native add-on answers with its own OK and FAILED values, so it needs no mod_native_ui.h. online_addon_wait is the number of the
// open wait; it is read inside create or join, which run right after the wait opens, on the same thread.
unsigned online_addon_wait(void){lock();unsigned n=wait_open?wait_number:0;unlock();return n;}
int online_addon_report(unsigned wait,int ok,const char *text){return mod_native_ui_addon_report(wait,ok?MOD_NATIVE_OK:MOD_NATIVE_FAILED,text);}
