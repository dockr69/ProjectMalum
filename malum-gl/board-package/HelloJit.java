// A loop hot enough to be compiled, under the garbage collector the game asks for, with objects for it to collect.
public final class HelloJit {
    public static void main(String[] args) {
        long start = System.nanoTime();
        for (int round = 0; round < 20000; round++) {
            int[] block = new int[10000];
            for (int i = 0; i < block.length; i++) block[i] = i ^ round;
            long sum = 0;
            for (int value : block) sum += value ^ round;
            if (sum != 49995000L) throw new AssertionError("round " + round + ": " + sum);
        }
        System.out.println("PASS jit: " + (System.nanoTime() - start) / 1000000 + " ms on " + System.getProperty("os.arch"));
    }
}
