/* SPDX-License-Identifier: MIT */
public final class RosettaLauncher extends HomebrewMIDlet {
    protected String applicationName() { return "Rosetta DOS"; }
    protected String[] instructions(int inputLayout) {
        return new String[] {"Experimental interpreter; no JIT",
            "Place COMMAND.COM in E:\\ROSETTA\\", "Soft left: keyboard; soft right: rotate",
            "Hold *: text view; tap *: asterisk",
            "Close keyboard for arrows; Sh then y for Y",
            "Hold 0-9 for digit; tap 1 for punctuation and _",
            "Optional A.IMG in the same folder", "C: DIR unsupported; limited program lookup",
            "Use EXIT to return"};
    }
}
