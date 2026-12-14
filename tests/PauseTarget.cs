using System.Threading;

internal static class PauseTarget
{
    private static void Main()
    {
        Thread.Sleep(Timeout.Infinite);
    }
}
