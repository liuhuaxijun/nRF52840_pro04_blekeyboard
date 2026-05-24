#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <app_event_manager.h>

/* 极薄入口：功能模块主要通过 SYS_INIT 钩子启动。 */
LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

int main(void)
{
	int err = app_event_manager_init();

	if (err) {
		LOG_ERR("Application Event Manager init failed: %d", err);
		return err;
	}

	LOG_INF("Matrix keyboard application started");

	return 0;
}
