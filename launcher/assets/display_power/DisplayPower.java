import android.os.IBinder;
import java.lang.reflect.Method;

public final class DisplayPower {
    public static void main(String[] args) throws Exception {
        int mode = args.length > 0 ? Integer.parseInt(args[0]) : 2;
        Class<?> sc = Class.forName("android.view.SurfaceControl");
        Method getIds = sc.getMethod("getPhysicalDisplayIds");
        Method getToken = sc.getMethod("getPhysicalDisplayToken", long.class);
        Method setPower = sc.getMethod("setDisplayPowerMode", IBinder.class, int.class);

        long[] ids = (long[]) getIds.invoke(null);
        if (ids == null || ids.length == 0) {
            System.out.println("NO_PHYSICAL_DISPLAY_IDS");
            System.exit(2);
        }
        for (long id : ids) {
            IBinder token = (IBinder) getToken.invoke(null, id);
            if (token == null) {
                System.out.println("NULL_TOKEN id=" + id);
                continue;
            }
            setPower.invoke(null, token, mode);
            System.out.println("SET_POWER_MODE_OK id=" + id + " mode=" + mode);
        }
    }
}
