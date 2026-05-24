#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <app_event_manager.h>

/*
 * 应用入口。
 *
 * 这个工程的 main() 很薄：它只初始化 App Event Manager。
 * 其他模块，例如 power_mgr、matrix_scan、usb_hid_transport，
 * 都通过 SYS_INIT(...) 注册到 Zephyr 启动流程中自动初始化。
 */
LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

int main(void)
{
	/* CAF/App Event Manager 必须先初始化，后续模块才能发布应用事件。 */
	int err = app_event_manager_init();

	if (err) {
		LOG_ERR("Application Event Manager init failed: %d", err);
		return err;
	}

	LOG_INF("Matrix keyboard application started");

	/*
	 * Zephyr 应用不需要在 main() 里写 while(1)。
	 * 输入回调、workqueue、USB 线程会在系统调度下继续运行。
	 */
	return 0;
}
