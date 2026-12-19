/* paramtest: 探针——验证 init 的 param 空间与 DAC 行为 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

extern int SetParameter(const char *key, const char *value);
extern int GetParameter(const char *key, char *value, unsigned int len);
extern int GetParameter_(const char *key, char *value, unsigned int len);

static void show(const char *key)
{
    char buf[256];
    memset(buf, 0, sizeof(buf));
    int r = GetParameter(key, buf, sizeof(buf));
    printf("[pt] GET %-32s rc=%d val=\"%s\"\n", key, r, buf);
    fflush(stdout);
}

static void setp(const char *key, const char *val)
{
    errno = 0;
    int r = SetParameter(key, val);
    printf("[pt] SET %-32s = %-6s rc=%d errno=%d\n", key, val, r, errno);
    fflush(stdout);
}

int main(void)
{
    printf("[pt] ==== paramtest start uid=%d ====\n", getuid());
    fflush(stdout);

    /* 1. ohos.para 里的常量：证明 param 服务与客户端通路 */
    show("const.product.model");
    show("const.product.name");

    /* 2. 只在模块 .para 里定义：证明 *.para 是否被加载 */
    show("samgr.cache.sa");
    show("persist.samgr.perf.ondemand");

    /* 3. 写入测试：常量不允许写，persist 应允许（root） */
    setp("persist.samgr.perf.ondemand", "false");
    setp("samgr.cache.sa", "0");
    setp("bootevent.samgr.ready", "true");
    setp("bootevent.paramtest.ready", "true");

    /* 4. 写后回读 */
    show("samgr.cache.sa");
    show("persist.samgr.perf.ondemand");

    printf("[pt] ==== paramtest done ====\n");
    fflush(stdout);
    return 0;
}
