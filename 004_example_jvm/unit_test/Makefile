# Path to the IOCipher JNI jar located in the parent directory
IOCIPHER_JAR = ../iocipher_linux-1.0.35.jar

all: run

compile_test:
	@echo ">> Compiling IOCipher Unit Test files..."
	# -encoding UTF-8: some test files contain UTF-8 characters, so the
	# suite must also compile on systems with a non-UTF-8 default encoding.
	# ../LargeFileScanner.java: the scanner helper lives in the parent dir.
	javac -encoding UTF-8 -cp "$(IOCIPHER_JAR):.:.." IOCipherUnitTest.java Test*.java ../LargeFileScanner.java

run: compile_test
	@echo ">> Running IOCipher Unit Tests..."
	# Enable assertions (-ea) and increase heap size (-Xmx512m) for stress tests
	# ".." on the classpath makes LargeFileScanner (parent dir) loadable.
	java -ea -Xmx512m -cp ".:..:$(IOCIPHER_JAR)" IOCipherUnitTest

clean:
	@echo ">> Cleaning up..."
	# Remove all compiled test class files
	rm -f *.class
	# Remove the test container database file (in case of hard crashes)
	rm -f unit_test_iocipher.db
