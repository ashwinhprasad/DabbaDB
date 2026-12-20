# conanfile.py
from conan import ConanFile

class DabbaDBConan(ConanFile):
    name = "dabbadb"
    version = "0.1"
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeToolchain", "CMakeDeps"

    # `tests` (default on) pulls in GTest; `playground` (default off) pulls in the
    # HTTP/JSON libraries for playground/backend. The playground image installs with
    # `-o playground=True -o tests=False`.
    options = {"playground": [True, False], "tests": [True, False]}
    default_options = {"playground": False, "tests": True}

    def requirements(self):
        if self.options.tests:
            self.requires("gtest/1.15.0")
        if self.options.playground:
            self.requires("cpp-httplib/0.18.3")
            self.requires("nlohmann_json/3.11.3")
