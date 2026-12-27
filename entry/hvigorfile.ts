import { getNode } from '@ohos/hvigor';
import { hapTasks, OhosHapContext, OhosPluginId } from '@ohos/hvigor-ohos-plugin';

if (process.env.CLIPBOARD_READ_PERMISSION === '1') {
    getNode(__filename).afterNodeEvaluate(node => {
        const context = node.getContext(OhosPluginId.OHOS_HAP_PLUGIN) as OhosHapContext;
        const options = context.getModuleJsonOpt();
        options.module.requestPermissions.push({
            name: 'ohos.permission.READ_PASTEBOARD',
            reason: '$string:clipboard_permission_reason',
            usedScene: { abilities: ['EntryAbility'], when: 'inuse' },
        });
        context.setModuleJsonOpt(options);
    });
}

export default { system: hapTasks, plugins: [] };
