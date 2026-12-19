/* libparaperm_checker.z.so 的 shim：
 * init 通过 dlopen 该库取 SELinux 参数写权限检查函数。
 * 本移植未部署 SELinux 策略，故一律放行（返回 0），
 * 只保留 donor 期望的符号集合，保证 dlopen/dlsym 全部成功。
 *
 * 【结论：此方案已废弃，留作记录】
 * 全允许 shim 只能骗过 SetParamCheck，GetParamList 返回 NULL 会让
 * param_server 拿不到 workspace size 而整体失效（v49 实测）。
 * 正确做法：直接放 donor 真的 libparaperm_checker.z.so + parameter_contexts（v51 起）。 */
int SetParamCheck(const char *paraName, const char *destContext, const void *info)
{
    (void)paraName; (void)destContext; (void)info;
    return 0;   /* 0 = 允许 */
}

void *GetParamList(void) { return 0; }

const char *GetParamLabel(const char *paraName)
{
    (void)paraName;
    return "u:object_r:default_param:s0";
}

int GetParamLabelIndex(const char *paraName) { (void)paraName; return 0; }

int InitParamSelinux(int mode) { (void)mode; return 0; }

void SetInitSelinuxLog(void) { }

void DestroyParamList(void) { }
