#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>

typedef void (*wds_async_cb_fn)(void *, void *, void *);
typedef void *(*qmi_alloc_finish_fn)(void *, void *, void **);
typedef int (*qmi_get_svc_fn)(void *);
typedef void *(*g_obj_ref_fn)(void *);
typedef void (*g_obj_unref_fn)(void *);
typedef void (*mm_ip_cfg_set_addr_fn)(void *, const char *);
typedef unsigned int (*mm_ip_cfg_get_method_fn)(void *);
typedef void (*mm_ip_cfg_set_method_fn)(void *, unsigned int);
typedef void *(*qmi_wds_bind_inp_new_fn)(void);
typedef int (*qmi_wds_bind_inp_set_fn)(void *, unsigned int, void **);
typedef void (*qmi_wds_bind_inp_unref_fn)(void *);
typedef void *(*qmi_wds_bind_finish_fn)(void *, void *, void **);
typedef void (*qmi_wds_bind_out_unref_fn)(void *);
typedef void (*qmi_wds_bind_fn)(void *, void *, unsigned int, void *,
                                wds_async_cb_fn, void *);
typedef void (*qmi_wds_port_bind_fn)(void *, void *, unsigned int, void *,
                                     wds_async_cb_fn, void *);

#define QMI_SVC_WDS 1
#define QMI_SUB_PRIMARY 1U
#define MM_BEARER_IP_METHOD_STATIC 2U
#define MM_BEARER_IP_METHOD_DHCP 3U

typedef struct {
  void *client;
  void *cancellable;
  void *port_source;
  void *orig_res;
  wds_async_cb_fn orig_cb;
  void *orig_ud;
  unsigned int sub_id;
} WdsPortBindCtx;

static void *ref_gobj(void *obj) {
  if (!obj) {
    return NULL;
  }
  g_obj_ref_fn fn = (g_obj_ref_fn)dlsym(RTLD_DEFAULT, "g_object_ref");
  return fn ? fn(obj) : obj;
}

static void unref_gobj(void *obj) {
  if (!obj) {
    return;
  }
  g_obj_unref_fn fn = (g_obj_unref_fn)dlsym(RTLD_DEFAULT, "g_object_unref");
  if (fn) {
    fn(obj);
  }
}

static unsigned int resolve_wds_sub_id(void) {
  unsigned int sub_id = QMI_SUB_PRIMARY;
  const char *env_sub = getenv("BANANARCHY_WDS_SUBSCRIPTION");
  if (env_sub && env_sub[0] != '\0') {
    char *end = NULL;
    unsigned long val = strtoul(env_sub, &end, 10);
    if (end && *end == '\0') {
      return (unsigned int)val;
    }
  }
  return sub_id;
}

static void on_wds_bind_done(void *source, void *res, void *user_data) {
  (void)user_data;
  qmi_wds_bind_finish_fn finish_fn =
    (qmi_wds_bind_finish_fn)dlsym(RTLD_DEFAULT, "qmi_client_wds_bind_subscription_finish");
  qmi_wds_bind_out_unref_fn unref_fn =
    (qmi_wds_bind_out_unref_fn)dlsym(RTLD_DEFAULT, "qmi_message_wds_bind_subscription_output_unref");
  if (finish_fn) {
    void *out = finish_fn(source, res, NULL);
    if (out && unref_fn) {
      unref_fn(out);
    }
  }
}

static int send_wds_bind_sub(void *client, unsigned int sub_id, void *cancellable,
                             wds_async_cb_fn cb, void *user_data) {
  if (!client || sub_id == 0U) {
    return 0;
  }
  qmi_wds_bind_inp_new_fn inp_new =
    (qmi_wds_bind_inp_new_fn)dlsym(RTLD_DEFAULT, "qmi_message_wds_bind_subscription_input_new");
  qmi_wds_bind_inp_set_fn inp_set =
    (qmi_wds_bind_inp_set_fn)dlsym(RTLD_DEFAULT, "qmi_message_wds_bind_subscription_input_set_subscription_id");
  qmi_wds_bind_inp_unref_fn inp_unref =
    (qmi_wds_bind_inp_unref_fn)dlsym(RTLD_DEFAULT, "qmi_message_wds_bind_subscription_input_unref");
  qmi_wds_bind_fn bind_sub =
    (qmi_wds_bind_fn)dlsym(RTLD_DEFAULT, "qmi_client_wds_bind_subscription");

  if (!inp_new || !inp_set || !inp_unref || !bind_sub) {
    return 0;
  }
  void *inp = inp_new();
  if (!inp) {
    return 0;
  }
  int sent = 0;
  if (inp_set(inp, sub_id, NULL)) {
    bind_sub(client, inp, 3U, cancellable, cb, user_data);
    sent = 1;
  }
  inp_unref(inp);
  return sent;
}

static void finish_port_bind_ctx(WdsPortBindCtx *ctx) {
  void *cb_source = ctx->port_source ? ctx->port_source : ctx->client;
  if (ctx->orig_cb) {
    ctx->orig_cb(cb_source, ctx->orig_res, ctx->orig_ud);
  }
  unref_gobj(ctx->orig_res);
  unref_gobj(ctx->port_source);
  unref_gobj(ctx->cancellable);
  unref_gobj(ctx->client);
  free(ctx);
}

static void on_sub_after_port_done(void *source, void *sub_res, void *user_data) {
  WdsPortBindCtx *ctx = (WdsPortBindCtx *)user_data;
  on_wds_bind_done(source, sub_res, NULL);
  finish_port_bind_ctx(ctx);
}

static void on_port_bind_done(void *source, void *res, void *user_data) {
  WdsPortBindCtx *ctx = (WdsPortBindCtx *)user_data;
  ctx->port_source = ref_gobj(source);
  ctx->orig_res = ref_gobj(res);
  if (!send_wds_bind_sub(ctx->client, ctx->sub_id, ctx->cancellable,
                         on_sub_after_port_done, ctx)) {
    finish_port_bind_ctx(ctx);
  }
}

static void wrap_wds_port_bind(const char *sym_name, void *self, void *input,
                               unsigned int timeout, void *cancellable,
                               wds_async_cb_fn callback, void *user_data) {
  qmi_wds_port_bind_fn real_fn = (qmi_wds_port_bind_fn)dlsym(RTLD_NEXT, sym_name);
  if (!real_fn) {
    return;
  }
  unsigned int sub_id = resolve_wds_sub_id();
  if (!self || !callback || sub_id == 0U) {
    real_fn(self, input, timeout, cancellable, callback, user_data);
    return;
  }
  WdsPortBindCtx *ctx = (WdsPortBindCtx *)calloc(1, sizeof(*ctx));
  if (!ctx) {
    real_fn(self, input, timeout, cancellable, callback, user_data);
    return;
  }
  ctx->client = ref_gobj(self);
  ctx->cancellable = ref_gobj(cancellable);
  ctx->orig_cb = callback;
  ctx->orig_ud = user_data;
  ctx->sub_id = sub_id;
  real_fn(self, input, timeout, cancellable, on_port_bind_done, ctx);
}

void qmi_client_wds_bind_mux_data_port(void *self, void *input, unsigned int timeout,
                                       void *cancellable, wds_async_cb_fn callback,
                                       void *user_data) {
  wrap_wds_port_bind("qmi_client_wds_bind_mux_data_port", self, input, timeout,
                     cancellable, callback, user_data);
}

void qmi_client_wds_bind_data_port(void *self, void *input, unsigned int timeout,
                                   void *cancellable, wds_async_cb_fn callback,
                                   void *user_data) {
  wrap_wds_port_bind("qmi_client_wds_bind_data_port", self, input, timeout,
                     cancellable, callback, user_data);
}

void mm_bearer_ip_config_set_address(void *self, const char *address) {
  mm_ip_cfg_set_addr_fn real_fn =
    (mm_ip_cfg_set_addr_fn)dlsym(RTLD_NEXT, "mm_bearer_ip_config_set_address");
  if (real_fn) {
    real_fn(self, address);
  }
  const char *force_env = getenv("BANANARCHY_WDS_FORCE_STATIC");
  if (force_env && force_env[0] == '0' && force_env[1] == '\0') {
    return;
  }
  if (!self || !address || address[0] == '\0') {
    return;
  }
  mm_ip_cfg_get_method_fn get_method =
    (mm_ip_cfg_get_method_fn)dlsym(RTLD_DEFAULT, "mm_bearer_ip_config_get_method");
  mm_ip_cfg_set_method_fn set_method =
    (mm_ip_cfg_set_method_fn)dlsym(RTLD_DEFAULT, "mm_bearer_ip_config_set_method");
  if (get_method && set_method && get_method(self) == MM_BEARER_IP_METHOD_DHCP) {
    set_method(self, MM_BEARER_IP_METHOD_STATIC);
  }
}

void *qmi_device_allocate_client_finish(void *self, void *res, void **error) {
  qmi_alloc_finish_fn real_fn =
    (qmi_alloc_finish_fn)dlsym(RTLD_NEXT, "qmi_device_allocate_client_finish");
  if (!real_fn) {
    return NULL;
  }
  void *client = real_fn(self, res, error);
  if (!client) {
    return NULL;
  }

  unsigned int sub_id = resolve_wds_sub_id();
  if (sub_id == 0U) {
    return client;
  }

  qmi_get_svc_fn get_svc =
    (qmi_get_svc_fn)dlsym(RTLD_DEFAULT, "qmi_client_get_service");
  if (!get_svc || get_svc(client) != QMI_SVC_WDS) {
    return client;
  }

  send_wds_bind_sub(client, sub_id, NULL, on_wds_bind_done, NULL);
  return client;
}
